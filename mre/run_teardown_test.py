#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Will Miles
# SPDX-License-Identifier: Apache-2.0
"""Host side of the Wi-Fi teardown / late RX pbuf free test.

Usage (any python with pyserial, e.g. PlatformIO's or ESP-IDF's):
  python run_teardown_test.py <chip>[_noguard] <port> [--size N] [--rate HZ]
        [--elf FIRMWARE.elf] [--log FILE] [--no-reset]

<chip>[_noguard] is the PlatformIO env name (esp32c3, esp32c3_noguard, ...); with an idf.py build
pass the chip and --elf build/rx_pbuf_teardown_mre.elf. Crash decoding needs the target's
addr2line/nm on PATH (or --toolchain-dir) and the ROM ELFs ($ESP_ROM_ELF_DIR, as exported by
ESP-IDF's export script, else PlatformIO's tool-esp-rom-elfs package).

Resets the board, watches its serial output, sends UDP datagrams of --size bytes to the
board while it reports READY, stops at QUEUED, and reports the outcome of phase A
(free after re-init, control) and phase B (free while the driver is down).
On a panic, fault addresses are decoded against the firmware ELF (addr2line) and the
chip's ROM ELF (nearest symbol).
"""
import argparse, glob, os, re, shutil, socket, subprocess, sys, threading, time
import serial

HERE = os.path.dirname(os.path.abspath(__file__))
ROM_DIR = os.environ.get("ESP_ROM_ELF_DIR") or os.path.expanduser("~/.platformio/packages/tool-esp-rom-elfs")
TOOLCHAIN_DIR = None   # --toolchain-dir; default: PATH
ROM_ELF = {"esp32c3": "esp32c3_rev3_rom.elf", "esp32c5": "esp32c5_rev*_rom.elf",
           "esp32c6": "esp32c6_rev0_rom.elf", "esp32": "esp32_rev0_rom.elf",
           "esp32s3": "esp32s3_rev0_rom.elf"}
PANIC_MARKERS = ("Guru Meditation", "panic'ed", "abort()", "Backtrace:", "MEPC", "rst:0x")


class Sender(threading.Thread):
    def __init__(self, ip, port, size, rate):
        super().__init__(daemon=True)
        self.dst, self.size, self.period = (ip, port), size, 1.0 / rate
        self.stop_evt, self.count = threading.Event(), 0

    def run(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        payload = bytes(i & 0xFF for i in range(self.size))
        while not self.stop_evt.is_set():
            s.sendto(payload, self.dst)
            self.count += 1
            time.sleep(self.period)


def chip_of(env):
    return env.split("_")[0]          # esp32c3_noguard -> esp32c3


def toolbin(env, tool):
    prefix = "xtensa-esp-elf" if chip_of(env) in ("esp32", "esp32s2", "esp32s3") else "riscv32-esp-elf"
    name = f"{prefix}-{tool}"
    return os.path.join(TOOLCHAIN_DIR, name) if TOOLCHAIN_DIR else (shutil.which(name) or name)


def rom_symbol(env, addr):
    pats = glob.glob(os.path.join(ROM_DIR, ROM_ELF.get(chip_of(env), "none")))
    if not pats:
        return None
    out = subprocess.run([toolbin(env, "nm"), "-n", sorted(pats)[-1]], capture_output=True, text=True).stdout
    best = None
    for line in out.splitlines():
        p = line.split()
        if len(p) == 3 and p[1].lower() in "tw":
            a = int(p[0], 16)
            if a <= addr:
                best = (p[2], addr - a)
            else:
                break
    return f"ROM {best[0]}+0x{best[1]:x} ({os.path.basename(sorted(pats)[-1])})" if best else None


def decode(env, lines, elf):
    addrs = []
    for l in lines:
        for a in re.findall(r"0x(4[0-9a-fA-F]{7})", l):
            if a not in addrs:
                addrs.append(a)
    res = []
    for a in addrs:
        ai = int(a, 16)
        if ai < 0x40070000 and chip_of(env) != "esp32":  # RISC-V mask ROM region
            res.append(f"0x{a}: {rom_symbol(env, ai)}")
            continue
        r = subprocess.run([toolbin(env, "addr2line"), "-pfiaC", "-e", elf, "0x" + a],
                           capture_output=True, text=True).stdout.strip()
        if "??" in r and ai < 0x40100000:
            r = rom_symbol(env, ai) or r
        res.append(r)
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("env"); ap.add_argument("port")
    ap.add_argument("--size", type=int, default=64)
    ap.add_argument("--rate", type=float, default=20.0)
    ap.add_argument("--timeout", type=float, default=420.0)
    ap.add_argument("--log")
    ap.add_argument("--no-reset", action="store_true")
    ap.add_argument("--elf", help="firmware ELF for crash decoding (default: .pio/build/<env>/firmware.elf)")
    ap.add_argument("--toolchain-dir", help="directory holding <prefix>-addr2line / -nm (default: PATH)")
    a = ap.parse_args()
    global TOOLCHAIN_DIR
    TOOLCHAIN_DIR = a.toolchain_dir
    elf = a.elf or os.path.join(HERE, ".pio", "build", a.env, "firmware.elf")
    log = open(a.log or os.path.join(HERE, f"run_{a.env}_{a.size}B_{time.strftime('%Y%m%d-%H%M%S')}.log"), "w")

    ser = serial.Serial(a.port, 115200, timeout=0.2)
    if not a.no_reset:
        ser.dtr = False; ser.rts = True; time.sleep(0.2); ser.rts = False

    sender, result, panic, panic_lines, deadline = None, {}, False, [], time.time() + a.timeout
    armed, closing, survived, done, cycles, no_data = False, None, [], False, None, []
    buf = b""
    while time.time() < deadline:
        buf += ser.read(4096)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode("utf-8", "replace").rstrip("\r")
            log.write(f"{time.time():.3f} {line}\n"); log.flush()
            m = re.match(r"READY phase=(\w+) ip=([\d.]+) port=(\d+)", line)
            if m and sender is None:
                sender = Sender(m.group(2), int(m.group(3)), a.size, a.rate); sender.start()
                print(f"[phase {m.group(1)}] board at {m.group(2)}, sending {a.size} B @ {a.rate:g} Hz")
            if line.startswith("QUEUED") and sender:
                sender.stop_evt.set(); print(f"  {line}  (sent {sender.count})"); sender = None
            m = re.match(r"QUEUED phase=(\w+) data=NO", line)
            if m:
                no_data.append(m.group(1))   # nothing was queued: the phase tests nothing
            m = re.match(r"TEARDOWN-TEST .*cycles=(\d+)", line)
            if m:
                cycles = int(m.group(1))
            if line.startswith(("TEARDOWN-TEST", "DEINIT", "REINIT", "CLOSE")):
                print(f"  {line}")
            m = re.match(r"CLOSE phase=(\w+)", line)
            if m:
                closing = m.group(1)
            m = re.match(r"SURVIVED phase=(\w+)(.*)", line)
            if m:
                closing = None; survived.append((m.group(1), m.group(2).strip())); print(f"  {line}")
            if line.startswith("TEARDOWN-TEST"):
                armed = True    # the boot banner before this (rst:0x..) is not a panic
            if armed and (any(k in line for k in PANIC_MARKERS) or panic):
                if not panic:
                    panic = True; deadline = min(deadline, time.time() + 3.0)
                    print(f"  PANIC: {line}")
                panic_lines.append(line)
            if line.startswith("DONE"):
                done = True; deadline = time.time()
    if sender:
        sender.stop_evt.set()
    corrupt = [ph for ph, st in survived if "integrity=CORRUPT" in st]
    verdict = ("CRASHED in phase " + str(closing)) if panic else ("HEAP CORRUPT in " + ",".join(corrupt)) if corrupt \
        else "incomplete (timeout)" if not done or cycles is None or len(survived) != 2 * cycles \
        else ("INCONCLUSIVE: no data queued in " + ",".join(no_data)) if no_data else "all phases survived"
    print(f"\nRESULT {a.env} size={a.size}: {verdict}  "
          f"(A = free after re-init, B = free while driver down; survived {len(survived)} phases)")
    for ph, st in survived:
        print(f"   {ph:4} {st}")
    if panic:
        print("Panic dump:")
        for l in panic_lines[:40]:
            print("   " + l)
        print("Decoded:")
        for d in decode(a.env, panic_lines, elf):
            print("   " + d)
    print(f"log: {log.name}")
    return 0 if verdict == "all phases survived" else 1


if __name__ == "__main__":
    sys.exit(main())
