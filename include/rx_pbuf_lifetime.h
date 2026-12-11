/*
 * SPDX-FileCopyrightText: 2026 Will Miles
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * esp-rx-pbuf-lifetime: lwIP-held RX pbufs from zero-copy drivers stay safe to free after their
 * esp_netif is destroyed (all drivers; backport of esp-idf 4179c6b72f for IDF < 6.2) and while
 * the Wi-Fi driver is deinitialised (Wi-Fi, all IDF versions). Works entirely through linker
 * wraps added by the build (CMakeLists.txt or rx_pbuf_lifetime.py); nothing needs to be called.
 */

/*
 * Optional release counters, for testing. Built only with CONFIG_RX_PBUF_LIFETIME_STATS
 * (ESP-IDF component) or -DRX_PBUF_LIFETIME_STATS (other builds); otherwise these functions do
 * not exist. They are declared weak: check for NULL before calling.
 */

/** Wi-Fi RX buffers released through the driver, and released directly (driver down, or the
 *  buffer came from an earlier driver instance). NULL on targets without native Wi-Fi. */
void rx_pbuf_lifetime_get_wifi_stats(uint32_t *driver_releases, uint32_t *direct_releases) __attribute__((weak));

/** Non-Wi-Fi RX pbufs that captured their driver callback (IDF < 6.2), and RX pbufs whose netif
 *  has no recorded driver config (upstream behaviour; see README, Limitations). Best effort. */
void rx_pbuf_lifetime_get_netif_stats(uint32_t *captured, uint32_t *unknown_netif) __attribute__((weak));

#ifdef __cplusplus
}
#endif
