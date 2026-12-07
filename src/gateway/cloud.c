#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_timer.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "secrets.h"
#include "cloud.h"

#define THINGSPEAK_BULK_URL "https://api.thingspeak.com/channels/" THINGSPEAK_CHANNEL_ID "/bulk_update.json"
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
#define BYTES_PER_READING 300
#define US_PER_SECOND 1000000LL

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

static int reading_json(char *out, size_t size, const reading_t *r, time_t now, int64_t now_us)
{
    time_t taken = now - (time_t)((now_us - r->taken_us) / US_PER_SECOND);
    struct tm utc;
    gmtime_r(&taken, &utc);
    char created_at[32];
    strftime(created_at, sizeof created_at, "%Y-%m-%dT%H:%M:%SZ", &utc);

    int len = snprintf(out, size, "{\"created_at\":\"%s\",\"" FIELD_ON_STAND "\":%d", created_at, r->room.on_stand);
    if (r->room.distance_cm >= 0) // out of range is left empty instead of charting -1
        len += snprintf(out + len, size - len, ",\"" FIELD_DISTANCE "\":%.1f", r->room.distance_cm);
    if (r->node_heard)
        len += snprintf(out + len, size - len, ",\"" FIELD_MOVING "\":%d", r->moved);
    if (r->room.light >= 0)
        len += snprintf(out + len, size - len, ",\"" FIELD_LIGHT "\":%.3f", r->room.light); // 0.000 dark .. 1.000 bright
    if (r->room.temp_ok)
        len += snprintf(out + len, size - len, ",\"" FIELD_TEMP "\":%.2f", r->room.temp_c);
    if (r->has_tuning)
        len += snprintf(out + len, size - len,
                        ",\"" FIELD_HZ "\":%.2f,\"" FIELD_CENTS "\":%.1f,\"" FIELD_STRING "\":%d,\"status\":\"node_%d\"",
                        r->tuning.hz, r->tuning.cents, r->tuning.string_index, r->tuning.node_id); // status names the sending node for the dashboard
    len += snprintf(out + len, size - len, "}");
    return len;
}

// One bulk_update request carries every reading with the time it was taken, so a backlog keeps its real times.
bool thingspeak_bulk_upload(const reading_t *readings, int count)
{
    size_t size = 96 + (size_t)count * BYTES_PER_READING;
    char *json = malloc(size);
    if (!json)
        return false;

    time_t now = time(NULL);
    int64_t now_us = esp_timer_get_time();
    int len = snprintf(json, size, "{\"write_api_key\":\"%s\",\"updates\":[", THINGSPEAK_WRITE_KEY);
    for (int i = 0; i < count; i++)
    {
        if (i > 0)
            json[len++] = ',';
        len += reading_json(json + len, size - len, &readings[i], now, now_us);
    }
    snprintf(json + len, size - len, "]}");

    char reply[64];
    int status = https_request(THINGSPEAK_BULK_URL, json, reply, sizeof reply);
    free(json);
    bool accepted = (status == 200 || status == 202) && strstr(reply, "true") != NULL;
    if (!accepted)
        ESP_LOGE(TAG, "ThingSpeak did not accept the upload (HTTP status %d), readings stay in the buffer", status);
    return accepted;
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
