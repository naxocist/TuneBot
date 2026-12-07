#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_now.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "nvs_flash.h"
#include "packet.h"
#include "secrets.h"
#include "network.h"

#define ONLINE BIT0
#define YEAR_2024_UNIX 1704067200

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
        esp_netif_sntp_start();
    }
}

static void on_espnow_packet(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len != sizeof(tunebot_packet_t))
        return;
    node_message_t message;
    memcpy(message.mac, info->src_addr, ESP_NOW_ETH_ALEN);
    memcpy(&message.packet, data, sizeof message.packet);
    xQueueSend(packets, &message, 0); // runs in the Wi-Fi task: never block it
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
    esp_sntp_config_t time_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    time_cfg.start = false; // started once Wi-Fi has an IP address
    ESP_ERROR_CHECK(esp_netif_sntp_init(&time_cfg));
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

bool network_is_online(void)
{
    return (xEventGroupGetBits(network_events) & ONLINE) != 0;
}

bool network_clock_is_set(void)
{
    return time(NULL) > YEAR_2024_UNIX;
}

// Unicast reply so the node knows this packet arrived. Each node becomes a peer the first time it is heard.
void network_send_ack(const uint8_t *mac, uint8_t node_id, uint32_t seq)
{
    if (!esp_now_is_peer_exist(mac))
    {
        esp_now_peer_info_t peer = {.channel = 0, .ifidx = WIFI_IF_STA};
        memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);
        if (esp_now_add_peer(&peer) != ESP_OK)
            return;
    }
    tunebot_ack_t ack = {.node_id = node_id, .seq = seq};
    esp_now_send(mac, (const uint8_t *)&ack, sizeof ack);
}
