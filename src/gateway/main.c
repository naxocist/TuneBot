#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "packet.h"
#include "room_sensors.h"
#include "stand.h"
#include "network.h"
#include "cloud.h"
#include "ota.h"

// Higher runs first. Sensors keep a steady reading rate on their own core. On the network
// core, node packets must be drained before their queue fills, and a Discord alert matters
// to the user sooner than the next dashboard point.
enum
{
    PRIO_UPLOAD = 2,
    PRIO_DISCORD = 3,
    PRIO_TUNING = 4,
    PRIO_SENSORS = 5,
};

enum
{
    NETWORK_CORE = 0,
    SENSOR_CORE = 1,
};

#define SMALL_STACK 4096
#define HTTPS_STACK 8192

#define SENSOR_PAUSE_MS 250
#define UPLOAD_PERIOD_MS 20000 // ThingSpeak free plan: at most one update per 15 s
#define NODE_SILENCE_MS 10000
#define TEMP_ALERT_C 35.0f
#define TEMP_CLEAR_C 33.0f
#define US_PER_MINUTE 60000000LL

#define NUM_STRINGS 6
static const char *STRING_NAME[NUM_STRINGS] = {"E2", "A2", "D3", "G3", "B3", "E4"};

typedef struct
{
    char text[160];
} alert_t;

static QueueHandle_t latest_room;
static QueueHandle_t latest_tuning;
static QueueHandle_t packet_queue;
static QueueHandle_t alert_queue;

static const char *TAG = "gateway";

static void alertf(const char *format, ...)
{
    alert_t alert;
    va_list args;
    va_start(args, format);
    vsnprintf(alert.text, sizeof alert.text, format, args);
    va_end(args);
    if (xQueueSend(alert_queue, &alert, 0) != pdTRUE)
        ESP_LOGW(TAG, "alert queue full, dropped: %s", alert.text);
}

static void check_temperature(const room_t *room)
{
    static bool too_hot = false;

    if (!room->temp_ok)
        return;

    if (!too_hot && room->temp_c >= TEMP_ALERT_C)
    {
        too_hot = true;
        alertf("Room too hot for the guitar: %.1f C", room->temp_c);
    }
    else if (too_hot && room->temp_c <= TEMP_CLEAR_C)
    {
        too_hot = false;
        alertf("Room temperature back to normal");
    }
}

static void check_stand(const room_t *room)
{
    static int64_t picked_up_at = 0;
    switch (stand_update(room->distance_cm))
    {
    case GUITAR_PICKED_UP:
        picked_up_at = esp_timer_get_time();
        alertf("Practice session started: guitar taken off the stand");
        break;
    case GUITAR_PUT_BACK:
        alertf("Practice session ended: guitar back on the stand after %d min",
               (int)((esp_timer_get_time() - picked_up_at) / US_PER_MINUTE));
        break;
    case STAND_UNCHANGED:
        break;
    }
}

static const char *tuning_words(const tunebot_packet_t *p, char *text, size_t size)
{
    if (p->state == ST_IN_TUNE)
        snprintf(text, size, "in tune (%+.1f cents)", p->cents);
    else
        snprintf(text, size, "%.1f cents %s", fabsf(p->cents), p->cents < 0 ? "flat" : "sharp");
    return text;
}

static void sensor_task(void *arg)
{
    while (1)
    {
        room_t room = {0};
        room_sensors_read(&room);
        check_temperature(&room);
        check_stand(&room);
        room.on_stand = guitar_on_stand();

        char temperature[32] = "temperature read error", distance[32] = "distance out of range", light[24] = "light read error";
        if (room.temp_ok)
            snprintf(temperature, sizeof temperature, "temperature %.1f C", room.temp_c);
        if (room.distance_cm >= 0)
            snprintf(distance, sizeof distance, "distance %.1f cm", room.distance_cm);
        if (room.light >= 0)
            snprintf(light, sizeof light, "light %.0f%%", room.light * 100);
        printf("[room]   %s | %s | %s | guitar %s\n", temperature, distance, light,
               room.on_stand ? "on stand" : "off stand");
        xQueueOverwrite(latest_room, &room);
        vTaskDelay(pdMS_TO_TICKS(SENSOR_PAUSE_MS));
    }
}

static void announce_in_tune(const tunebot_packet_t *reading)
{
    static int announced_string = -1;
    if (reading->state == ST_IN_TUNE && reading->string_index != announced_string)
    {
        announced_string = reading->string_index;
        alertf("%s is in tune (%+.1f cents)", STRING_NAME[reading->string_index], reading->cents);
    }
    else if (reading->state != ST_IN_TUNE && reading->string_index == announced_string)
    {
        announced_string = -1;
    }
}

static void tuning_task(void *arg)
{
    uint32_t received = 0, lost = 0, expected_seq = 0;
    while (1)
    {
        tunebot_packet_t packet;
        if (xQueueReceive(packet_queue, &packet, pdMS_TO_TICKS(NODE_SILENCE_MS)) != pdTRUE)
        {
            ESP_LOGW(TAG, "no packets from the node for %d s, check that ESPNOW_CHANNEL matches the Wi-Fi channel",
                     NODE_SILENCE_MS / 1000);
            continue;
        }

        if (received > 0 && packet.seq > expected_seq)
            lost += packet.seq - expected_seq;
        expected_seq = packet.seq + 1;
        if (++received == 1)
            ESP_LOGI(TAG, "node %d connected", packet.node_id);

        if (packet.state == ST_NO_SIGNAL || packet.string_index >= NUM_STRINGS)
            continue;

        char state[32];
        printf("[node %d] string %s, %.2f Hz, %s%s | packets received %lu of %lu\n", packet.node_id,
               STRING_NAME[packet.string_index], packet.hz, tuning_words(&packet, state, sizeof state),
               packet.moving ? ", guitar moving" : "", (unsigned long)received, (unsigned long)(received + lost));
        xQueueOverwrite(latest_tuning, &packet);
        announce_in_tune(&packet);
    }
}

static void discord_task(void *arg)
{
    while (1)
    {
        alert_t alert;
        xQueueReceive(alert_queue, &alert, portMAX_DELAY);
        network_wait_until_online();
        discord_post(alert.text);
    }
}

static void upload_task(void *arg)
{
    TickType_t last_upload = xTaskGetTickCount();
    while (1)
    {
        vTaskDelayUntil(&last_upload, pdMS_TO_TICKS(UPLOAD_PERIOD_MS));
        network_wait_until_online();

        room_t room;
        if (xQueuePeek(latest_room, &room, 0) != pdTRUE)
            continue;
        tunebot_packet_t tuning;
        bool new_tuning = xQueueReceive(latest_tuning, &tuning, 0) == pdTRUE;
        thingspeak_upload(&room, new_tuning ? &tuning : NULL);
    }
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set("gateway", ESP_LOG_INFO);
    esp_log_level_set("network", ESP_LOG_INFO);
    esp_log_level_set("cloud", ESP_LOG_INFO);
    esp_log_level_set("ota", ESP_LOG_INFO);
    printf("\n[boot]   TuneBot gateway\n");

    latest_room = xQueueCreate(1, sizeof(room_t));
    latest_tuning = xQueueCreate(1, sizeof(tunebot_packet_t));
    packet_queue = xQueueCreate(16, sizeof(tunebot_packet_t));
    alert_queue = xQueueCreate(8, sizeof(alert_t));

    room_sensors_init();
    network_start(packet_queue);
    ota_server_start();
    alertf("Gateway online, firmware %s", firmware_version());

    xTaskCreatePinnedToCore(sensor_task, "sensors", SMALL_STACK, NULL, PRIO_SENSORS, NULL, SENSOR_CORE);
    xTaskCreatePinnedToCore(tuning_task, "tuning", SMALL_STACK, NULL, PRIO_TUNING, NULL, NETWORK_CORE);
    xTaskCreatePinnedToCore(discord_task, "discord", HTTPS_STACK, NULL, PRIO_DISCORD, NULL, NETWORK_CORE);
    xTaskCreatePinnedToCore(upload_task, "upload", HTTPS_STACK, NULL, PRIO_UPLOAD, NULL, NETWORK_CORE);
}
