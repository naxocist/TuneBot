#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_now.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "packet.h"
#include "secrets.h"
#include "network.h"

#define ONLINE BIT0

static const char *TAG = "network";
static EventGroupHandle_t network_events;
static QueueHandle_t packets;

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        xEventGroupClearBits(network_events, ONLINE);
        ESP_LOGW(TAG, "Wi-Fi lost, reconnecting");
        esp_wifi_connect();
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        uint8_t channel;
        wifi_second_chan_t unused;
        esp_wifi_get_channel(&channel, &unused);
        ip_event_got_ip_t *got_ip = data;
        ESP_LOGI(TAG, "Wi-Fi connected, IP " IPSTR ", channel %d (set the node's ESPNOW_CHANNEL to this)",
                 IP2STR(&got_ip->ip_info.ip), channel);
        xEventGroupSetBits(network_events, ONLINE);
    }
}

static void on_espnow_packet(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len == sizeof(tunebot_packet_t))
        xQueueSend(packets, data, 0); // runs in the Wi-Fi task: never block it
}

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

static void join_wifi(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL));

    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, WIFI_SSID, sizeof cfg.sta.ssid);
    strlcpy((char *)cfg.sta.password, WIFI_PASS, sizeof cfg.sta.password);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE)); // power save sleeps through ESP-NOW packets
}

void network_start(QueueHandle_t packet_queue)
{
    packets = packet_queue;
    network_events = xEventGroupCreate();
    init_nvs();
    join_wifi();
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_espnow_packet));
}

void network_wait_until_online(void)
{
    xEventGroupWaitBits(network_events, ONLINE, pdFALSE, pdTRUE, portMAX_DELAY);
}
