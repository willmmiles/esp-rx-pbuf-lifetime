# esp-rx-pbuf-lifetime

Keeps lwIP-held RX packets safe to free after their network interface is destroyed or the Wi-Fi driver is shut down, on ESP-IDF 5.x and later. Works as a PlatformIO library (Arduino or ESP-IDF framework) or as an ESP-IDF component, with no code changes in the application.

`mre/` is a minimal ESP-IDF project that reproduces the Wi-Fi driver crash and shows the fix; see [mre/README.md](mre/README.md).

Tested on hardware with ESP-IDF 5.5 (ESP32 and ESP32-C3 over Wi-Fi, ESP32 over Ethernet, in a downstream application) and ESP-IDF 6.2 (ESP32, ESP32-C3 and ESP32-C5, with the MRE). It is meant for ESP-IDF 5.0 and later; for versions before 5.5 the relevant code was checked against the 5.1 source, but not built or tested.

## Usage

**PlatformIO:** add the repository to `lib_deps`, pinned to a commit:

```ini
lib_deps = https://github.com/willmmiles/esp-rx-pbuf-lifetime.git#<commit>
```

**ESP-IDF:** add the repository directory to `EXTRA_COMPONENT_DIRS` in the project's top-level `CMakeLists.txt`, before `project()`:

```cmake
list(APPEND EXTRA_COMPONENT_DIRS "path/to/esp-rx-pbuf-lifetime")
```

Nothing needs to be called.

Release counters for testing are available as an option, declared in `include/rx_pbuf_lifetime.h`. They are off by default. To build them, enable `CONFIG_RX_PBUF_LIFETIME_STATS` in menuconfig (ESP-IDF component), or add `-D RX_PBUF_LIFETIME_STATS` to `build_flags` (PlatformIO).

## Background

With zero-copy receive (`CONFIG_LWIP_L2_TO_L3_COPY=n`, the default), network drivers pass their own RX buffers to lwIP, wrapped in custom pbufs made by `esp_pbuf_allocate()`. Whoever frees such a pbuf last returns the buffer to the driver. Packets can stay queued in a socket for a long time, so that release can happen long after the interface has gone away. Two ESP-IDF problems follow:

1. **The pbuf depends on its `esp_netif`.** Before ESP-IDF 6.2, the pbuf stores a raw `esp_netif_t*` and releases the buffer through it. Destroying the netif while packets are still queued (for example arduino-esp32 v3 `WiFi.mode(WIFI_OFF)` or `ETH.end()`) leaves those pbufs dangling, and freeing them later jumps through freed memory. This affects every zero-copy driver. Fixed upstream in esp-idf [4179c6b72f](https://github.com/espressif/esp-idf/commit/4179c6b72f) (ESP-IDF 6.2).
2. **The Wi-Fi driver cannot take buffers back while it is deinitialised.** On the chips whose ROM linker scripts provide `ppRecycleRxPkt()` (ESP32-S3, C2, C3, C5, C6, C61 and (on ESP-IDF 6.2) S31; seen on C3 and C5 hardware), releasing an RX buffer between `esp_wifi_deinit()` and the next `esp_wifi_init()` faults inside the mask-ROM `ppRecycleRxPkt()`, through a NULL pointer; presumably the ROM code reaches driver state that `esp_wifi_deinit()` has freed. ESP32 and ESP32-S2 take that function from the Wi-Fi library instead of ROM, and do not fault. Not fixed upstream as of ESP-IDF 6.2.

## How it works

Everything is done with linker `--wrap`; nothing needs to be called.

- **`netif_rx_pbuf.c`** backports the upstream fix for IDF < 6.2 (on later versions its wrappers pass straight through). `esp_netif_t` is opaque outside esp_netif, so a small table keyed by netif shadows each netif's RX free callback and driver handle. It is kept up to date by wrapping every public function that sets them: `esp_netif_new()` (driver config passed inline), `esp_netif_attach()` (handle only, recorded before the driver's `post_attach` runs, so a config that `post_attach` sets takes precedence) and `esp_netif_set_driver_config()`. `esp_pbuf_allocate()` copies them into each pbuf, so the pbuf no longer needs the netif. `esp_netif_destroy()` removes the table entry.
- **`wifi_rx_release.c`** handles the Wi-Fi driver. It assumes that every Wi-Fi RX buffer lent to lwIP is a heap allocation, which the driver's own release frees after some bookkeeping (consistent with the MRE; not confirmed by Espressif). Wi-Fi RX pbufs record the driver "generation" they came from (bumped by each `esp_wifi_init()`). A pbuf is released through the driver only while the driver is up and of the same generation; otherwise the buffer is freed directly, since the bookkeeping it belonged to no longer exists. `esp_wifi_deinit()` waits for any release already in progress before the driver is torn down.

The build chooses what to compile: the Wi-Fi layer only on chips with native Wi-Fi (not ESP32-P4, whose Wi-Fi goes through `esp_wifi_remote`). There are two build descriptions to keep in step:

- `CMakeLists.txt` (ESP-IDF component): adds the wraps as interface link options of the component, which is linked whole (`WHOLE_ARCHIVE`).
- `library.json` + `rx_pbuf_lifetime.py` (PlatformIO): the script adds the wraps to the library's own build environment, so they reach the firmware link only when the library is actually used.

## Limitations

- The table holds 8 netifs (Wi-Fi ones included). An unrecorded netif keeps upstream behaviour, except Wi-Fi interfaces on chips with the Wi-Fi layer, which do not depend on the table.
- Wi-Fi interfaces are recognised by their lwIP names (`st`, `ap`, `na`, set by `wlanif_init_sta/ap/nan`). A netif using one of those names with another driver would have its buffers released as Wi-Fi buffers.
- As with the upstream fix, a pbuf keeps the driver handle it was allocated with, so a driver's RX free callback must still work with that handle after the netif is destroyed.
- If `esp_wifi_deinit()` fails, buffers released during the attempt bypass the driver's bookkeeping. For `ESP_ERR_WIFI_NOT_STOPPED` (returned before anything is torn down) the driver is still up and the skew lasts until it is deinitialised and initialised again. For any other error the driver is treated as down: the IDF can return an error after the driver is already gone, and a buffer released into a dead driver crashes, while one freed directly only skews the bookkeeping until the next `esp_wifi_init()` resets it. One exception: if the Wi-Fi library's own deinit fails, ESP-IDF still considers Wi-Fi initialised, so the next `esp_wifi_init()` does not re-initialise it and the skew is not reset. On ESP-IDF 6.2 that call returns `ESP_ERR_INVALID_STATE`, and buffers then keep bypassing the driver.

## License

Apache License 2.0, as ESP-IDF (layer 1 follows esp-idf 4179c6b72f).
