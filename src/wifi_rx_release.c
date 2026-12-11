/*
 * SPDX-FileCopyrightText: 2026 Will Miles
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * esp-rx-pbuf-lifetime, layer 2: Wi-Fi RX buffers must be releasable while the Wi-Fi driver is down.
 *
 * Applies to every ESP-IDF version, including 6.2. Built only for targets with native Wi-Fi.
 *
 * Releasing a Wi-Fi RX buffer between esp_wifi_deinit() and the next esp_wifi_init() faults on
 * the chips whose ROM linker scripts provide ppRecycleRxPkt(): ESP32-S3, C2, C3, C5, C6, C61 and
 * (IDF 6.2) S31. Seen on hardware on C3 (IDF 5.5 and 6.2) and C5 (IDF 6.2): the backtrace
 * ends in the mask-ROM ppRecycleRxPkt(), with a load access fault at MTVAL 0x130 on RISC-V, i.e.
 * through a NULL pointer. Our best guess is that the ROM code reaches the driver through state
 * that esp_wifi_deinit() has freed (the ROM linker scripts list a pp_wdev_funcs table for these
 * chips). ESP32 and ESP32-S2 take ppRecycleRxPkt() from the Wi-Fi library instead of ROM, and
 * do not fault.
 *
 * Assumption: every Wi-Fi RX buffer ("eb") lent to lwIP is a heap allocation that the driver's
 * own release eventually free()s, after some bookkeeping; esp_wifi_deinit() does not free buffers
 * still held by lwIP, and esp_wifi_init() starts the bookkeeping afresh. This is consistent with
 * the MRE (mre/): buffers freed directly after deinit leave the heap intact. Confirmation from
 * Espressif would be welcome.
 *
 * So Wi-Fi RX pbufs carry the eb and the driver "generation" they came from, and are released:
 *   - driver up and same generation -> esp_wifi_internal_free_rx_buffer(eb)  (keeps bookkeeping)
 *   - otherwise (driver down, or eb from an earlier driver instance) -> free(eb), skipping
 *     bookkeeping that no longer exists.
 * esp_wifi_init()/esp_wifi_deinit() are wrapped to track the generation; deinit waits for any
 * driver release already in progress before the driver is torn down.
 *
 * Link with: -Wl,--wrap=esp_wifi_init -Wl,--wrap=esp_wifi_deinit
 *            (added by CMakeLists.txt or rx_pbuf_lifetime.py)
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_private/wifi.h"       // esp_wifi_internal_free_rx_buffer
#include "esp_netif.h"
#include "esp_netif_net_stack.h"    // esp_netif_get_netif_impl
#include "lwip/pbuf.h"
#include "lwip/netif.h"
#include "lwip/mem.h"
#include "rx_pbuf_lifetime.h"
#include "rx_pbuf_internal.h"

static atomic_uint s_generation;   // bumped on every successful esp_wifi_init()
static atomic_bool s_driver_up;
static atomic_int  s_inflight;     // driver releases currently in progress
#ifdef RX_PBUF_LIFETIME_STATS
static atomic_uint s_n_driver, s_n_direct;
#endif

typedef struct {
  struct pbuf_custom p;            // must be first
  void *eb;
  unsigned generation;
} wifi_rx_pbuf_t;

static void wifi_rx_pbuf_free(struct pbuf *pbuf)
{
  wifi_rx_pbuf_t *w = (wifi_rx_pbuf_t *)pbuf;
  atomic_fetch_add(&s_inflight, 1);
  if (atomic_load(&s_driver_up) && w->generation == atomic_load(&s_generation)) {
    esp_wifi_internal_free_rx_buffer(w->eb);
    RX_PBUF_STAT(atomic_fetch_add(&s_n_driver, 1));
  } else {
    free(w->eb);
    RX_PBUF_STAT(atomic_fetch_add(&s_n_direct, 1));
  }
  atomic_fetch_sub(&s_inflight, 1);
  mem_free(w);
}

// Wi-Fi lwIP netifs are created by wlanif_init_sta/ap/nan, which name them "st", "ap", "na".
bool rx_pbuf_wifi_owns(esp_netif_t *esp_netif)
{
  const struct netif *n = (const struct netif *)esp_netif_get_netif_impl(esp_netif);
  if (!n) return false;
  const char a = n->name[0], b = n->name[1];
  return (a == 's' && b == 't') || (a == 'a' && b == 'p') || (a == 'n' && b == 'a');
}

struct pbuf *rx_pbuf_wifi_alloc(void *buffer, size_t len, void *l2_buff)
{
  wifi_rx_pbuf_t *w = (wifi_rx_pbuf_t *)mem_malloc(sizeof(wifi_rx_pbuf_t));
  if (!w) return NULL;               // caller releases l2_buff
  w->p.custom_free_function = wifi_rx_pbuf_free;
  w->eb = l2_buff;
  w->generation = atomic_load(&s_generation);
  struct pbuf *p = pbuf_alloced_custom(PBUF_RAW, len, PBUF_REF, &w->p, buffer, len);
  if (!p) mem_free(w);
  return p;
}

esp_err_t __real_esp_wifi_init(const wifi_init_config_t *config);
esp_err_t __real_esp_wifi_deinit(void);

esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t *config)
{
  esp_err_t err = __real_esp_wifi_init(config);
  // Only a down -> up transition is a new driver instance. When already initialised, IDF 5.x
  // returns ESP_OK without doing anything (6.2 returns ESP_ERR_INVALID_STATE); bumping the
  // generation then would send the running driver's buffers past its bookkeeping.
  if (err == ESP_OK && !atomic_load(&s_driver_up)) {
    atomic_fetch_add(&s_generation, 1);
    atomic_store(&s_driver_up, true);
  }
  return err;
}

esp_err_t __wrap_esp_wifi_deinit(void)
{
  bool was_up = atomic_exchange(&s_driver_up, false);   // new releases now bypass the driver
  while (atomic_load(&s_inflight) > 0) vTaskDelay(1);    // let releases already inside it finish
  esp_err_t err = __real_esp_wifi_deinit();
  // An error does not mean the driver survived: wifi_deinit_internal() (IDF 5.1 - 6.2) also
  // returns errors from cleanup after the driver is gone (e.g. sleep retention), or from a blob
  // deinit that failed part-way. Only ESP_ERR_WIFI_NOT_STOPPED, checked before anything is torn
  // down, proves it is intact. On any other error assume it is down: a wrong guess only skews
  // its bookkeeping (buffers freed directly) until the next esp_wifi_init(), which then starts
  // a new generation, while the opposite guess would call into a dead driver.
  // Releases made in the window above were freed directly either way, with the same harmless skew.
  if (err == ESP_ERR_WIFI_NOT_STOPPED && was_up) atomic_store(&s_driver_up, true);
  return err;
}

#ifdef RX_PBUF_LIFETIME_STATS
void rx_pbuf_lifetime_get_wifi_stats(uint32_t *driver_releases, uint32_t *direct_releases)
{
  if (driver_releases) *driver_releases = atomic_load(&s_n_driver);
  if (direct_releases) *direct_releases = atomic_load(&s_n_direct);
}
#endif
