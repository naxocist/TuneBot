#include <stdio.h>
#include <string.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "secrets.h"
#include "cloud.h"

#define THINGSPEAK_URL "https://api.thingspeak.com/update"
#define FIELD_TEMP "field1"
#define FIELD_DISTANCE "field2"
#define FIELD_LIGHT "field3"
#define FIELD_ON_STAND "field4"
#define FIELD_HZ "field5"
#define FIELD_CENTS "field6"
#define FIELD_STRING "field7"
#define FIELD_MOVING "field8"

#define HTTP_TIMEOUT_MS 8000
#define REQUEST_FAILED -1

static const char *TAG = "cloud";

typedef struct
{
    char *text;
    size_t size;
    size_t len;
} reply_t;

static esp_err_t collect_reply(esp_http_client_event_t *event)
{
    reply_t *reply = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && reply->len + event->data_len < reply->size)
    {
        memcpy(reply->text + reply->len, event->data, event->data_len);
        reply->len += event->data_len;
        reply->text[reply->len] = '\0';
    }
    return ESP_OK;
}

// GET when json is NULL, otherwise POST it. Returns the HTTP status.
static int https_request(const char *url, const char *json, char *reply_text, size_t reply_size)
{
    reply_t reply = {.text = reply_text, .size = reply_size};
    reply_text[0] = '\0';
    esp_http_client_config_t cfg = {
        .url = url,
        .method = json ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .event_handler = collect_reply,
        .user_data = &reply,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = HTTP_TIMEOUT_MS,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (json)
    {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, json, strlen(json));
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    return err == ESP_OK ? status : REQUEST_FAILED;
}

void thingspeak_upload(const room_t *room, const tunebot_packet_t *tuning)
{
    char url[320];
    int len = snprintf(url, sizeof url,
                       THINGSPEAK_URL "?api_key=%s&" FIELD_DISTANCE "=%.1f&" FIELD_ON_STAND "=%d",
                       THINGSPEAK_WRITE_KEY, room->distance_cm, room->on_stand);
    if (room->light >= 0)
        len += snprintf(url + len, sizeof url - len, "&" FIELD_LIGHT "=%.3f", room->light); // 0.000 dark .. 1.000 bright
    if (room->temp_ok)
        len += snprintf(url + len, sizeof url - len, "&" FIELD_TEMP "=%.2f", room->temp_c);
    if (tuning)
        snprintf(url + len, sizeof url - len,
                 "&" FIELD_HZ "=%.2f&" FIELD_CENTS "=%.1f&" FIELD_STRING "=%d&" FIELD_MOVING "=%d&status=node_%d",
                 tuning->hz, tuning->cents, tuning->string_index, tuning->moving, tuning->node_id); // status names the sending node for the dashboard

    char entry_id[16];
    int status = https_request(url, NULL, entry_id, sizeof entry_id);
    bool accepted = status == 200 && strcmp(entry_id, "0") != 0;
    if (accepted)
        ESP_LOGI(TAG, "ThingSpeak entry %s saved", entry_id);
    else
        ESP_LOGE(TAG, "ThingSpeak rejected the update (HTTP status %d), check the Write API key", status);
}

void discord_post(const char *message)
{
    char json[256];
    snprintf(json, sizeof json, "{\"content\":\"TuneBot: %s\"}", message); // messages contain no quotes

    char reply[64];
    int status = https_request(DISCORD_WEBHOOK_URL, json, reply, sizeof reply);
    if (status == 200 || status == 204)
        ESP_LOGI(TAG, "Discord message sent");
    else
        ESP_LOGE(TAG, "Discord failed (HTTP status %d), check the webhook URL", status);
}
