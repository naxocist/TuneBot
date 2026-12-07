#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "packet.h"
#include "room_sensors.h"
#include "stand.h"
#include "network.h"
#include "backlog.h"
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
#define UPLOAD_BATCH 50        // readings per bulk upload, so a full backlog drains in 4 uploads
#define MAX_NODES 8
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

typedef struct
{
    bool seen;
    uint32_t last_seq, received, lost, duplicates;
} node_link_t;

// Counts one packet for its node. Returns false for a retry of a packet that already arrived.
static bool count_packet(node_link_t *link, const tunebot_packet_t *packet)
{
    if (link->seen && packet->seq == link->last_seq)
    {
        link->duplicates++;
        return false;
    }
    if (!link->seen)
        ESP_LOGI(TAG, "node %d connected", packet->node_id);
    else if (packet->seq < link->last_seq)
        ESP_LOGI(TAG, "node %d restarted", packet->node_id);
    else
        link->lost += packet->seq - link->last_seq - 1;
    link->seen = true;
    link->last_seq = packet->seq;
    link->received++;
    return true;
}

// Set by the tuning task for every node packet (heartbeats included), read and cleared by the
// upload task, so "moving" covers the whole 20 s period instead of the one reading that is uploaded.
static EventGroupHandle_t node_activity;
#define NODE_HEARD BIT0
#define NODE_MOVED BIT1

static void tuning_task(void *arg)
{
    static node_link_t nodes[MAX_NODES];
    while (1)
    {
        node_message_t message;
        if (xQueueReceive(packet_queue, &message, pdMS_TO_TICKS(NODE_SILENCE_MS)) != pdTRUE)
        {
            ESP_LOGW(TAG, "no packets from the node for %d s, check that ESPNOW_CHANNEL matches the Wi-Fi channel",
                     NODE_SILENCE_MS / 1000);
            continue;
        }

        tunebot_packet_t packet = message.packet;
        if (packet.node_id >= MAX_NODES)
            continue;
        network_send_ack(message.mac, packet.node_id, packet.seq);
        node_link_t *link = &nodes[packet.node_id];
        if (!count_packet(link, &packet))
            continue;
        xEventGroupSetBits(node_activity, packet.moving ? NODE_HEARD | NODE_MOVED : NODE_HEARD);

        if (packet.state == ST_NO_SIGNAL || packet.string_index >= NUM_STRINGS)
            continue;

        char state[32];
        printf("[node %d] string %s, %.2f Hz, %s%s | packets received %lu of %lu, duplicates ignored %lu\n", packet.node_id,
               STRING_NAME[packet.string_index], packet.hz, tuning_words(&packet, state, sizeof state),
               packet.moving ? ", guitar moving" : "", (unsigned long)link->received,
               (unsigned long)(link->received + link->lost), (unsigned long)link->duplicates);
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

// Store-and-forward: every reading goes into the backlog first and leaves it only after ThingSpeak confirms it.
static void upload_task(void *arg)
{
    static reading_t batch[UPLOAD_BATCH];
    TickType_t last_upload = xTaskGetTickCount();
    while (1)
    {
        vTaskDelayUntil(&last_upload, pdMS_TO_TICKS(UPLOAD_PERIOD_MS));

        reading_t reading = {.taken_us = esp_timer_get_time()};
        if (xQueuePeek(latest_room, &reading.room, 0) == pdTRUE)
        {
            EventBits_t activity = xEventGroupClearBits(node_activity, NODE_HEARD | NODE_MOVED); // returns the bits before clearing
            reading.node_heard = activity & NODE_HEARD;
            reading.moved = activity & NODE_MOVED;
            reading.has_tuning = xQueueReceive(latest_tuning, &reading.tuning, 0) == pdTRUE;
            if (!backlog_push(&reading))
                ESP_LOGW(TAG, "buffer full, the oldest reading was dropped");
        }

        if (!network_is_online())
        {
            printf("[cloud]  offline, %d readings waiting in the buffer\n", backlog_count());
            continue;
        }
        if (!network_clock_is_set())
        {
            printf("[cloud]  waiting for internet time, %d readings waiting in the buffer\n", backlog_count());
            continue;
        }

        int count = backlog_peek(batch, UPLOAD_BATCH);
        if (count == 0)
            continue;
        if (thingspeak_bulk_upload(batch, count))
        {
            backlog_remove(count);
            printf("[cloud]  uploaded %d readings, %d still waiting in the buffer\n", count, backlog_count());
        }
        else
            printf("[cloud]  upload failed, %d readings kept in the buffer for the next try\n", backlog_count());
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
    packet_queue = xQueueCreate(16, sizeof(node_message_t));
    alert_queue = xQueueCreate(8, sizeof(alert_t));
    node_activity = xEventGroupCreate();

    room_sensors_init();
    network_start(packet_queue);
    ota_server_start();
    alertf("Gateway online, firmware %s", firmware_version());

    xTaskCreatePinnedToCore(sensor_task, "sensors", SMALL_STACK, NULL, PRIO_SENSORS, NULL, SENSOR_CORE);
    xTaskCreatePinnedToCore(tuning_task, "tuning", SMALL_STACK, NULL, PRIO_TUNING, NULL, NETWORK_CORE);
    xTaskCreatePinnedToCore(discord_task, "discord", HTTPS_STACK, NULL, PRIO_DISCORD, NULL, NETWORK_CORE);
    xTaskCreatePinnedToCore(upload_task, "upload", HTTPS_STACK, NULL, PRIO_UPLOAD, NULL, NETWORK_CORE);
}
