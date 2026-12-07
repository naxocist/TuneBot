#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "espnow_link.h"

#define ACK_WAIT_MS 50
#define MAX_RETRIES 3

static const uint8_t BROADCAST[ESP_NOW_ETH_ALEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static uint8_t gateway_mac[ESP_NOW_ETH_ALEN];
static volatile bool gateway_heard;
static bool gateway_is_peer;
static volatile uint32_t acked_seq = UINT32_MAX;
static SemaphoreHandle_t ack_arrived;

static volatile uint32_t sent_count, retried_count, failed_count;

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void start_radio_without_joining_wifi(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE));
}

static void add_peer(const uint8_t *mac)
{
    esp_now_peer_info_t peer = {.channel = ESPNOW_CHANNEL, .ifidx = WIFI_IF_STA};
    memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));
}

// Runs in the Wi-Fi task: only record the acknowledgement and wake the sender.
static void on_ack(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len != sizeof(tunebot_ack_t))
        return;
    tunebot_ack_t ack;
    memcpy(&ack, data, sizeof ack);
    if (ack.node_id != NODE_ID)
        return;
    if (!gateway_heard)
    {
        memcpy(gateway_mac, info->src_addr, ESP_NOW_ETH_ALEN);
        gateway_heard = true;
    }
    acked_seq = ack.seq;
    xSemaphoreGive(ack_arrived);
}

void espnow_link_init(void)
{
    init_nvs();
    start_radio_without_joining_wifi();
    ESP_ERROR_CHECK(esp_now_init());
    ack_arrived = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_ack));
    add_peer(BROADCAST);
}

// Broadcast until the gateway answers once, then send only to the gateway.
static const uint8_t *destination(void)
{
    if (gateway_heard && !gateway_is_peer)
    {
        add_peer(gateway_mac);
        gateway_is_peer = true;
        printf("[radio]  gateway found at " MACSTR ", sending to it directly from now on\n", MAC2STR(gateway_mac));
    }
    return gateway_is_peer ? gateway_mac : BROADCAST;
}

static bool wait_for_ack(uint32_t seq)
{
    const TickType_t limit = pdMS_TO_TICKS(ACK_WAIT_MS);
    const TickType_t start = xTaskGetTickCount();
    while (acked_seq != seq)
    {
        TickType_t waited = xTaskGetTickCount() - start;
        if (waited >= limit || xSemaphoreTake(ack_arrived, limit - waited) != pdTRUE)
            return acked_seq == seq;
    }
    return true;
}

void espnow_link_send(tunebot_packet_t *packet)
{
    static uint32_t seq = 0;
    packet->node_id = NODE_ID;
    packet->seq = seq++;
    sent_count++;

    const uint8_t *to = destination();
    for (int attempt = 0; attempt <= MAX_RETRIES; attempt++)
    {
        if (attempt > 0)
            retried_count++;
        xSemaphoreTake(ack_arrived, 0);
        esp_now_send(to, (const uint8_t *)packet, sizeof *packet);
        if (wait_for_ack(packet->seq))
            return;
    }
    failed_count++;
}

void espnow_link_counts(uint32_t *sent, uint32_t *retried, uint32_t *failed)
{
    *sent = sent_count;
    *retried = retried_count;
    *failed = failed_count;
}
