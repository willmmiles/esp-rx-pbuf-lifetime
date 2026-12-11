/*
 * SPDX-FileCopyrightText: 2026 Will Miles
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Internal interface between the two layers of esp-rx-pbuf-lifetime. Not part of the public API.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_netif.h"
#include "lwip/pbuf.h"

// Optional release counters (rx_pbuf_lifetime_get_*_stats). ESP-IDF component builds set this
// with CONFIG_RX_PBUF_LIFETIME_STATS (Kconfig); other builds pass -DRX_PBUF_LIFETIME_STATS.
#if defined(CONFIG_RX_PBUF_LIFETIME_STATS) && !defined(RX_PBUF_LIFETIME_STATS)
#define RX_PBUF_LIFETIME_STATS 1
#endif
#ifdef RX_PBUF_LIFETIME_STATS
#define RX_PBUF_STAT(x) (x)
#else
#define RX_PBUF_STAT(x) ((void)0)
#endif

// Layer 2 (wifi_rx_release.c). Built only on targets with native Wi-Fi; referenced weakly
// from layer 1, so on other targets these resolve to NULL and layer 1 handles every netif.
bool rx_pbuf_wifi_owns(esp_netif_t *esp_netif) __attribute__((weak));
struct pbuf *rx_pbuf_wifi_alloc(void *buffer, size_t len, void *l2_buff) __attribute__((weak));
