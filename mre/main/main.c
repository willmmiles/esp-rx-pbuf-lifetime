/*
 * SPDX-FileCopyrightText: 2026 Will Miles
 *
 * SPDX-License-Identifier: Apache-2.0
 */
//
// Does freeing a Wi-Fi RX pbuf while the Wi-Fi driver is deinitialised crash?
//
// One boot runs CYCLES cycles of two phases; each phase:
//   connect as STA -> bind UDP socket on TEST_PORT and do NOT read it ->
//   print "READY phase=<P> ip=<ip> port=<port>" every second until datagrams are queued ->
//   print "QUEUED phase=<P> bytes=<n>" -> esp_wifi_stop() + esp_wifi_deinit() (netif kept) ->
//   phase A (control): esp_wifi_init()/start again, THEN close(socket)
//   phase B (test)   : close(socket) while the driver is deinitialised
//   -> print "SURVIVED phase=<P> heap=<free> min=<min> integrity=<ok|CORRUPT> driver_rel=<n> direct_rel=<n>".
// The *_rel counters come from the esp-rx-pbuf-lifetime component's optional stats, which
// sdkconfig.defaults enables (CONFIG_RX_PBUF_LIFETIME_STATS). The symbol is weak: without the
// component they read 0 and guard=no.
// close() drains the socket's recvmbox: pbuf_free -> esp_pbuf_free -> wifi_free ->
// esp_wifi_internal_free_rx_buffer -> ppRecycleRxPkt. On S3/C2/C3/C5/C6/C61/S31 that is the ROM copy, which
// faults through a NULL pointer once esp_wifi_deinit() has run (expected fault in phase B).
// The host side (run_teardown_test.py) sends the UDP packets and records the outcome.
//
// Credentials: menuconfig ("RX pbuf teardown MRE"), or a header named by -DWIFI_CREDENTIALS_H=
// that defines WIFI_SSID, WIFI_PASS and WIFI_BSSID as string literals.

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "nvs_flash.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#ifdef WIFI_CREDENTIALS_H
#include WIFI_CREDENTIALS_H
#else
#define WIFI_SSID CONFIG_MRE_WIFI_SSID
#define WIFI_PASS CONFIG_MRE_WIFI_PASSWORD
#define WIFI_BSSID CONFIG_MRE_WIFI_BSSID
#endif

#define TEST_PORT 5555
#define READY_TIMEOUT_S 90
#define CYCLES CONFIG_MRE_CYCLES

// Provided by the esp-rx-pbuf-lifetime component, if linked.
void rx_pbuf_lifetime_get_wifi_stats(uint32_t *driver_releases, uint32_t *direct_releases) __attribute__((weak));

static EventGroupHandle_t s_events;
#define GOT_IP_BIT BIT0
static esp_ip4_addr_t s_ip;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
  else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    xEventGroupClearBits(s_events, GOT_IP_BIT);
    esp_wifi_connect();  // fails harmlessly once the driver is stopped
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    s_ip = ((ip_event_got_ip_t *)data)->ip_info.ip;
    xEventGroupSetBits(s_events, GOT_IP_BIT);
  }
}

static void wifi_up(void)
{
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  wifi_config_t wc = { 0 };
  strlcpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid));
  strlcpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password));
  unsigned b[6];
  if (sscanf(WIFI_BSSID, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
    for (int i = 0; i < 6; i++) wc.sta.bssid[i] = (uint8_t)b[i];
    wc.sta.bssid_set = true;
  }
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
  ESP_ERROR_CHECK(esp_wifi_start());
}

static void wifi_down(void)
{
  ESP_ERROR_CHECK(esp_wifi_stop());
  ESP_ERROR_CHECK(esp_wifi_deinit());
}

static void run_phase(const char *phase, bool free_while_down)
{
  xEventGroupWaitBits(s_events, GOT_IP_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

  int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(TEST_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
  bind(sock, (struct sockaddr *)&addr, sizeof(addr));

  // FIONREAD needs CONFIG_LWIP_SO_RCVBUF (off by default), so peek instead: MSG_PEEK leaves
  // the datagram (and its pbuf) queued in the socket.
  char peek;
  int queued = -1;
  for (int s = 0; s < READY_TIMEOUT_S && queued < 0; s++) {
    printf("READY phase=%s ip=" IPSTR " port=%d\n", phase, IP2STR(&s_ip), TEST_PORT);
    vTaskDelay(pdMS_TO_TICKS(1000));
    queued = recv(sock, &peek, 1, MSG_PEEK | MSG_DONTWAIT);
  }
  vTaskDelay(pdMS_TO_TICKS(1000));   // let the recvmbox fill up
  printf("QUEUED phase=%s data=%s\n", phase, queued >= 0 ? "yes" : "NO (timeout)");
  vTaskDelay(pdMS_TO_TICKS(500));    // host stops sending

  printf("DEINIT phase=%s\n", phase);
  wifi_down();
  if (!free_while_down) {
    printf("REINIT phase=%s\n", phase);
    wifi_up();
  }
  printf("CLOSE phase=%s driver=%s\n", phase, free_while_down ? "down" : "reinitialised");
  fflush(stdout);
  close(sock);
  bool heap_ok = heap_caps_check_integrity_all(true);
  uint32_t drv = 0, dir = 0;
  if (rx_pbuf_lifetime_get_wifi_stats) rx_pbuf_lifetime_get_wifi_stats(&drv, &dir);
  printf("SURVIVED phase=%s heap=%u min=%u integrity=%s guard=%s driver_rel=%lu direct_rel=%lu\n", phase,
         (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(), heap_ok ? "ok" : "CORRUPT",
         rx_pbuf_lifetime_get_wifi_stats ? "yes" : "no", (unsigned long)drv, (unsigned long)dir);
  if (free_while_down) wifi_up();    // reconnect for any further phase
}

void app_main(void)
{
  esp_chip_info_t ci;
  esp_chip_info(&ci);
  printf("TEARDOWN-TEST idf=%s model=%d rev=%d cycles=%d\n", esp_get_idf_version(), ci.model, ci.revision, CYCLES);

  ESP_ERROR_CHECK(nvs_flash_init());
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();
  s_events = xEventGroupCreate();
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

  wifi_up();
  char label[8];
  for (int c = 1; c <= CYCLES; c++) {
    snprintf(label, sizeof(label), "A%d", c); run_phase(label, false);
    snprintf(label, sizeof(label), "B%d", c); run_phase(label, true);
  }
  printf("DONE\n");
  for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
