# MRE: freeing a Wi-Fi RX pbuf while the Wi-Fi driver is deinitialised

Minimal ESP-IDF project that shows a crash when an lwIP-held Wi-Fi RX pbuf is freed between `esp_wifi_deinit()` and the next `esp_wifi_init()`, on the chips that take `ppRecycleRxPkt()` from ROM (ESP32-S3, C2, C3, C5, C6, C61 and (on ESP-IDF 6.2) S31), and that the component in the parent directory prevents it.

## What it does

One boot runs `CONFIG_MRE_CYCLES` cycles of two phases. Each phase:

1. Connects as a station and binds a UDP socket on port 5555 that it never reads.
2. Prints `READY` until datagrams from the host are queued in the socket, so the socket's receive mailbox holds zero-copy RX pbufs (`CONFIG_LWIP_L2_TO_L3_COPY=n`, the default).
3. Calls `esp_wifi_stop()` and `esp_wifi_deinit()`. The netif is kept, so only the driver goes away.
4. Frees the queued pbufs with `close()`:
   - **Phase A (control):** after `esp_wifi_init()`/`esp_wifi_start()` again.
   - **Phase B (test):** while the driver is still deinitialised.
5. Prints `SURVIVED` with the free heap, a heap integrity check and the component's release counters (enabled in `sdkconfig.defaults`).

In phase B, `close()` drains the mailbox: `pbuf_free()` → `esp_pbuf_free()` → the Wi-Fi driver's RX free callback → `esp_wifi_internal_free_rx_buffer()` → `ppRecycleRxPkt()`. On those chips that is the mask-ROM copy, and the call faults through a NULL pointer (on RISC-V a load access fault with `MTVAL` 0x130), presumably because it reaches driver state that `esp_wifi_deinit()` has freed. ESP32 and ESP32-S2 take `ppRecycleRxPkt()` from the Wi-Fi library instead of ROM and do not fault.

## Build

Wi-Fi credentials: `idf.py menuconfig` → *RX pbuf teardown MRE*. Alternatively, name a header with `-DWIFI_CREDENTIALS_H=\"file.h\"` that defines `WIFI_SSID`, `WIFI_PASS` and `WIFI_BSSID` as string literals (`WIFI_BSSID` may be `""`).

- **ESP-IDF:** `idf.py set-target esp32c3 && idf.py build flash`. Add `-DNO_RX_GUARD=1` to the first `idf.py` call (and delete `build/` when switching) to build without the component.
- **PlatformIO:** `pio run -e esp32c3 -t upload`, or `-e esp32c3_noguard` for the stock behaviour. The default platform is pioarduino 55.03.37 (ESP-IDF 5.5.2). Put local overrides, such as another ESP-IDF tree, in `platformio_local.ini`.

## Run

The host side sends the UDP datagrams and records the outcome. It needs Python with pyserial:

```sh
python run_teardown_test.py esp32c3_noguard /dev/ttyACM0 --size 64
python run_teardown_test.py esp32c3 /dev/ttyACM0 --size 1200
```

The first argument is the PlatformIO env (chip, plus `_noguard` for the stock build). With an `idf.py` build, pass the chip and `--elf build/rx_pbuf_teardown_mre.elf`. If the board panics, fault addresses are decoded against the firmware ELF and the chip's ROM ELF. That needs the target's `addr2line` and `nm` on `PATH` or `--toolchain-dir`, and the ROM ELFs from `$ESP_ROM_ELF_DIR` or PlatformIO's `tool-esp-rom-elfs`.

Expected result: the stock build survives phase A1 and crashes in phase B1 on the chips listed above (confirmed on C3 and C5, see below). With the component, all phases survive with heap integrity `ok`, and phase B reports direct releases (`direct_rel`) for the buffers freed while the driver was down. The runner exits with status 0 only if every phase survived with data queued; a phase in which no datagrams were queued is reported as inconclusive.

## Verified so far

- **Hardware, ESP-IDF release/v6.2:**
  - ESP32-C3 (rev 0.4) and ESP32-C5 (rev 1.0): stock crashes in phase B1, at 64 B and 1200 B datagrams.
  - ESP32: stock survives.
  - With the component, ESP32-C3, ESP32-C5 and ESP32: all phases survive, heap stable, integrity `ok`.
- **ESP32-S3, C2, C6, C61 and S31:** `ppRecycleRxPkt()` comes from ROM, per the ROM linker scripts. Not yet run on hardware.
- **ESP-IDF 5.5:** the ROM linker scripts are the same as on 6.2. The full fix is hardware-tested in a downstream application on 5.5 (ESP32-C3, ESP32). This MRE has not yet been run on 5.5.
