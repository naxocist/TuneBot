#include <string.h>
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "espnow_link.h"

static const uint8_t BROADCAST[ESP_NOW_ETH_ALEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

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

void espnow_link_init(void)
{
    init_nvs();
    start_radio_without_joining_wifi();
    ESP_ERROR_CHECK(esp_now_init());

    esp_now_peer_info_t everyone = {.channel = ESPNOW_CHANNEL, .ifidx = WIFI_IF_STA};
    memcpy(everyone.peer_addr, BROADCAST, sizeof BROADCAST);
    ESP_ERROR_CHECK(esp_now_add_peer(&everyone));
}

static volatile uint32_t sent_count, failed_count;

void espnow_link_send(tunebot_packet_t *packet)
{
    static uint32_t seq = 0;
    packet->node_id = NODE_ID;
    packet->seq = seq++;
    if (ESP_ERROR_CHECK_WITHOUT_ABORT(esp_now_send(BROADCAST, (const uint8_t *)packet, sizeof *packet)) == ESP_OK)
        sent_count++;
    else
        failed_count++;
}

void espnow_link_counts(uint32_t *sent, uint32_t *failed)
{
    *sent = sent_count;
    *failed = failed_count;
}
