// gateway.c - TuneBot Gateway (ESP32 #2)
//
//   Core 1  sensor_task : KY-001 temp (GPIO4), HC-SR04 distance (Trig 18 / Echo 19),
//                         KY-018 light (GPIO34). Prints one line per reading and
//                         decides "guitar on stand" + temperature alerts.
//   Core 0  cloud_task  : joins Wi-Fi, receives node packets over ESP-NOW, uploads
//                         the latest values to ThingSpeak every UPLOAD_PERIOD_MS
//                         (fields 1-4 room, 5-8 tuning) and posts alerts to Discord.
//
// Fill in src/secrets.h first (copy from secrets.example.h).

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_now.h"
#include "packet.h"
#include "secrets.h"

#define PIN_DS18B20 GPIO_NUM_4
#define PIN_TRIG GPIO_NUM_18
#define PIN_ECHO GPIO_NUM_19
#define LDR_CHANNEL ADC_CHANNEL_6 /* GPIO34 */

#define UPLOAD_PERIOD_MS 20000  /* ThingSpeak free plan: at most one update per 15 s */
#define STAND_CM 20.0f          /* closer than this = guitar is on the stand */
#define STAND_CONFIRM 5         /* readings in a row (~5 s) before the state flips */
#define STAND_ANNOUNCE_MS 15000 /* state must hold this long before Discord hears about it */
#define TEMP_ALERT_C 35.0f
#define TEMP_CLEAR_C 33.0f

static const char *TAG = "gateway";

typedef struct
{
    float temp_c; /* NAN-like flag below if missing */
    bool temp_ok;
    float dist_cm; /* < 0 = no reading */
    int light;
    bool on_stand;
} reading_t;

static volatile bool s_on_stand = false;   /* debounced, written by sensor_task */
static volatile int64_t s_stand_since = 0; /* when s_on_stand last changed */
static QueueHandle_t s_latest;             /* length 1, always the newest reading */
static QueueHandle_t s_alerts;             /* char[160] messages for Discord */
static QueueHandle_t s_packets;            /* tunebot_packet_t from the node */
static EventGroupHandle_t s_net;
#define NET_UP BIT0

/* =============== 1-Wire / DS18B20 (bit-banged) =============== */
static portMUX_TYPE s_ow_mux = portMUX_INITIALIZER_UNLOCKED;

static void ow_init(void)
{
    gpio_config_t c = {
        .pin_bit_mask = 1ULL << PIN_DS18B20,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&c);
    gpio_set_level(PIN_DS18B20, 1);
}

static bool ow_reset(void)
{
    portENTER_CRITICAL(&s_ow_mux);
    gpio_set_level(PIN_DS18B20, 0);
    esp_rom_delay_us(480);
    gpio_set_level(PIN_DS18B20, 1);
    esp_rom_delay_us(70);
    int presence = !gpio_get_level(PIN_DS18B20);
    portEXIT_CRITICAL(&s_ow_mux);
    esp_rom_delay_us(410);
    return presence;
}

static void ow_write_bit(int bit)
{
    portENTER_CRITICAL(&s_ow_mux);
    gpio_set_level(PIN_DS18B20, 0);
    esp_rom_delay_us(bit ? 6 : 60);
    gpio_set_level(PIN_DS18B20, 1);
    esp_rom_delay_us(bit ? 64 : 10);
    portEXIT_CRITICAL(&s_ow_mux);
}

static int ow_read_bit(void)
{
    portENTER_CRITICAL(&s_ow_mux);
    gpio_set_level(PIN_DS18B20, 0);
    esp_rom_delay_us(6);
    gpio_set_level(PIN_DS18B20, 1);
    esp_rom_delay_us(9);
    int b = gpio_get_level(PIN_DS18B20);
    esp_rom_delay_us(55);
    portEXIT_CRITICAL(&s_ow_mux);
    return b;
}

static void ow_write_byte(uint8_t v)
{
    for (int i = 0; i < 8; i++)
        ow_write_bit((v >> i) & 1);
}
static uint8_t ow_read_byte(void)
{
    uint8_t v = 0;
    for (int i = 0; i < 8; i++)
        v |= (uint8_t)(ow_read_bit() << i);
    return v;
}

static uint8_t ow_crc8(const uint8_t *d, int n)
{
    uint8_t crc = 0;
    for (int i = 0; i < n; i++)
    {
        uint8_t in = d[i];
        for (int b = 0; b < 8; b++)
        {
            uint8_t mix = (crc ^ in) & 1;
            crc >>= 1;
            if (mix)
                crc ^= 0x8C;
            in >>= 1;
        }
    }
    return crc;
}

/* 0 = ok, -1 = no sensor, -2 = CRC error */
static int ds18b20_read(float *temp_c)
{
    if (!ow_reset())
        return -1;
    ow_write_byte(0xCC);
    ow_write_byte(0x44);
    vTaskDelay(pdMS_TO_TICKS(750));
    if (!ow_reset())
        return -1;
    ow_write_byte(0xCC);
    ow_write_byte(0xBE);
    uint8_t sp[9];
    for (int i = 0; i < 9; i++)
        sp[i] = ow_read_byte();
    if (ow_crc8(sp, 8) != sp[8])
        return -2;
    *temp_c = (int16_t)((sp[1] << 8) | sp[0]) / 16.0f;
    return 0;
}

/* =============== HC-SR04 =============== */
static void ultrasonic_init(void)
{
    gpio_config_t t = {.pin_bit_mask = 1ULL << PIN_TRIG, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&t);
    gpio_set_level(PIN_TRIG, 0);
    gpio_config_t e = {.pin_bit_mask = 1ULL << PIN_ECHO, .mode = GPIO_MODE_INPUT};
    gpio_config(&e);
}

/* cm, or -1 = no echo, -2 = out of range */
static float ultrasonic_read_cm(void)
{
    gpio_set_level(PIN_TRIG, 1);
    esp_rom_delay_us(10);
    gpio_set_level(PIN_TRIG, 0);
    int64_t t0 = esp_timer_get_time();
    while (gpio_get_level(PIN_ECHO) == 0)
        if (esp_timer_get_time() - t0 > 30000)
            return -1;
    int64_t start = esp_timer_get_time();
    while (gpio_get_level(PIN_ECHO) == 1)
        if (esp_timer_get_time() - start > 30000)
            return -2;
    return (esp_timer_get_time() - start) / 58.0f;
}

/* =============== alerts =============== */
static void alert(const char *msg)
{
    char buf[160];
    strlcpy(buf, msg, sizeof buf);
    if (xQueueSend(s_alerts, buf, 0) != pdTRUE)
        ESP_LOGW(TAG, "alert queue full, dropped: %s", msg);
}

/* =============== sensor task (core 1) =============== */
static void sensor_task(void *arg)
{
    ow_init();
    ultrasonic_init();
    adc_oneshot_unit_handle_t adc;
    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&ucfg, &adc));
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, LDR_CHANNEL, &ccfg));

    bool on_stand = false, temp_high = false;
    int streak = 0;
    int n = 0;
    float hist[5] = {-1, -1, -1, -1, -1};
    int hi = 0;

    while (1)
    {
        reading_t r = {0};
        int tr = ds18b20_read(&r.temp_c); /* ~0.75 s, paces the loop */
        r.temp_ok = (tr == 0);
        r.dist_cm = ultrasonic_read_cm();
        adc_oneshot_read(adc, LDR_CHANNEL, &r.light);

        /* guitar on stand: median of the last 5 distances, then STAND_CONFIRM readings in a row */
        hist[hi] = r.dist_cm;
        hi = (hi + 1) % 5;
        float sorted[5];
        memcpy(sorted, hist, sizeof sorted);
        for (int i = 1; i < 5; i++)
            for (int j = i; j > 0 && sorted[j - 1] > sorted[j]; j--)
            {
                float t = sorted[j];
                sorted[j] = sorted[j - 1];
                sorted[j - 1] = t;
            }
        float med = sorted[2];
        bool near = (med >= 0 && med < STAND_CM);
        if (near != on_stand)
        {
            if (++streak >= STAND_CONFIRM)
            {
                on_stand = near;
                streak = 0;
                s_on_stand = on_stand;
                s_stand_since = esp_timer_get_time();
            }
        }
        else
        {
            streak = 0;
        }
        r.on_stand = on_stand;

        /* temperature alert with hysteresis */
        if (r.temp_ok)
        {
            if (!temp_high && r.temp_c >= TEMP_ALERT_C)
            {
                temp_high = true;
                char m[96];
                snprintf(m, sizeof m, "Room too hot for the guitar: %.1f C", r.temp_c);
                alert(m);
            }
            else if (temp_high && r.temp_c <= TEMP_CLEAR_C)
            {
                temp_high = false;
                alert("Room temperature back to normal");
            }
        }

        printf("#%d  temp %s%.2f C  dist %.1f cm  light %d  stand %s\n", n++,
               r.temp_ok ? "" : "(ERR) ", r.temp_ok ? r.temp_c : 0.0f,
               r.dist_cm, r.light, on_stand ? "YES" : "no");

        xQueueOverwrite(s_latest, &r);
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

/* =============== Wi-Fi =============== */
static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        xEventGroupClearBits(s_net, NET_UP);
        ESP_LOGW(TAG, "Wi-Fi lost (reason %d), reconnecting...", d->reason);
        esp_wifi_connect();
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        uint8_t ch;
        wifi_second_chan_t sc;
        esp_wifi_get_channel(&ch, &sc);
        ESP_LOGI(TAG, "Wi-Fi up, IP " IPSTR ", channel %d (the node must use this channel for ESP-NOW)",
                 IP2STR(&e->ip_info.ip), ch);
        xEventGroupSetBits(s_net, NET_UP);
    }
}

static void wifi_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, WIFI_SSID, sizeof wc.sta.ssid);
    strlcpy((char *)wc.sta.password, WIFI_PASS, sizeof wc.sta.password);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* Power save makes the radio sleep between beacons and miss ESP-NOW packets. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
}

/* =============== ESP-NOW receive =============== */
static void espnow_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len != sizeof(tunebot_packet_t))
        return;                     /* not ours */
    xQueueSend(s_packets, data, 0); /* runs in the Wi-Fi task: never block */
}

static void espnow_start(void)
{
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(espnow_recv));
    ESP_LOGI(TAG, "ESP-NOW listening");
}

static const char *STRING_NAME[6] = {"E2", "A2", "D3", "G3", "B3", "E4"};

/* =============== HTTPS helpers =============== */
static char s_resp[64];
static int s_resp_len;

static esp_err_t http_evt(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA && s_resp_len + e->data_len < (int)sizeof s_resp)
    {
        memcpy(s_resp + s_resp_len, e->data, e->data_len);
        s_resp_len += e->data_len;
        s_resp[s_resp_len] = 0;
    }
    return ESP_OK;
}

static void thingspeak_upload(const reading_t *r, const tunebot_packet_t *pk)
{
    char url[320];
    int len = snprintf(url, sizeof url,
                       "https://api.thingspeak.com/update?api_key=%s&field2=%.1f&field3=%d&field4=%d",
                       THINGSPEAK_WRITE_KEY, r->dist_cm, r->light, r->on_stand ? 1 : 0);
    if (r->temp_ok)
        len += snprintf(url + len, sizeof url - len, "&field1=%.2f", r->temp_c);
    if (pk && pk->state != ST_NO_SIGNAL)
        snprintf(url + len, sizeof url - len, "&field5=%.2f&field6=%.1f&field7=%d&field8=%d",
                 pk->hz, pk->cents, pk->string_index, pk->moving); /* field7: 0 = E2 ... 5 = E4 */

    s_resp_len = 0;
    s_resp[0] = 0;
    esp_http_client_config_t c = {
        .url = url,
        .event_handler = http_evt,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
    };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    esp_err_t err = esp_http_client_perform(h);
    int status = esp_http_client_get_status_code(h);
    esp_http_client_cleanup(h);

    if (err != ESP_OK)
        ESP_LOGE(TAG, "ThingSpeak: %s", esp_err_to_name(err));
    else if (status != 200 || strcmp(s_resp, "0") == 0)
        ESP_LOGE(TAG, "ThingSpeak rejected the update (HTTP %d, body '%s'): check the Write API Key or wait 15 s", status, s_resp);
    else
        ESP_LOGI(TAG, "ThingSpeak OK, entry #%s", s_resp);
}

static void discord_post(const char *msg)
{
    char body[256];
    snprintf(body, sizeof body, "{\"content\":\"TuneBot: %s\"}", msg); /* messages contain no quotes */
    esp_http_client_config_t c = {
        .url = DISCORD_WEBHOOK_URL,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
    };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    esp_http_client_set_header(h, "Content-Type", "application/json");
    esp_http_client_set_post_field(h, body, strlen(body));
    esp_err_t err = esp_http_client_perform(h);
    int status = esp_http_client_get_status_code(h);
    esp_http_client_cleanup(h);
    if (err != ESP_OK || (status != 200 && status != 204))
        ESP_LOGE(TAG, "Discord failed (%s, HTTP %d): check the webhook URL", esp_err_to_name(err), status);
    else
        ESP_LOGI(TAG, "Discord sent: %s", msg);
}

/* =============== cloud task (core 0) =============== */
static void cloud_task(void *arg)
{
    wifi_start();
    xEventGroupWaitBits(s_net, NET_UP, pdFALSE, pdTRUE, portMAX_DELAY);
    espnow_start();
    discord_post("Gateway online");

    int64_t last_upload = 0, last_pkt_time = 0;
    tunebot_packet_t last_pkt = {0};
    bool have_pkt = false;
    uint32_t expected_seq = 0, received = 0, lost = 0;
    int in_tune_string = -1;  /* string we already announced as in tune */
    int announced_stand = -1; /* -1 = nothing said yet */
    int64_t session_start = 0, last_nopkt_log = 0;

    while (1)
    {
        char msg[160];
        tunebot_packet_t pk;
        while (xQueueReceive(s_packets, &pk, 0) == pdTRUE)
        {
            if (have_pkt && pk.seq > expected_seq)
                lost += pk.seq - expected_seq;
            expected_seq = pk.seq + 1;
            if (!have_pkt)
                ESP_LOGI(TAG, "first ESP-NOW packet from node %d (seq %lu)", pk.node_id, (unsigned long)pk.seq);
            received++;
            have_pkt = true;
            if (pk.state != ST_NO_SIGNAL)
            {
                last_pkt = pk;
                last_pkt_time = esp_timer_get_time();
            }
            if (pk.state != ST_NO_SIGNAL)
                printf("node %d seq %lu: %s %.2f Hz %+.1f cents state %d  (delivered %lu / %lu)\n",
                       pk.node_id, (unsigned long)pk.seq, STRING_NAME[pk.string_index % 6], pk.hz, pk.cents,
                       pk.state, (unsigned long)received, (unsigned long)(received + lost));
            if (pk.state == ST_IN_TUNE && pk.string_index != in_tune_string && pk.string_index < 6)
            {
                in_tune_string = pk.string_index;
                char m[64];
                snprintf(m, sizeof m, "%s is in tune (%+.1f cents)", STRING_NAME[pk.string_index], pk.cents);
                alert(m);
            }
            else if (pk.state == ST_FLAT || pk.state == ST_SHARP)
            {
                if (pk.string_index == in_tune_string)
                    in_tune_string = -1; /* drifted: may announce again */
            }
        }
        /* wake for alerts, or once a second to check the upload timer */
        if (xQueueReceive(s_alerts, msg, pdMS_TO_TICKS(200)) == pdTRUE)
        {
            xEventGroupWaitBits(s_net, NET_UP, pdFALSE, pdTRUE, portMAX_DELAY);
            discord_post(msg);
        }
        /* stand changes: only announce a state that has held for STAND_ANNOUNCE_MS,
           so jitter and Wi-Fi outages never produce a burst of start/end messages */
        bool st = s_on_stand;
        if ((int)st != announced_stand &&
            esp_timer_get_time() - s_stand_since > STAND_ANNOUNCE_MS * 1000LL &&
            (xEventGroupGetBits(s_net) & NET_UP))
        {
            char m[96];
            if (announced_stand == -1)
            {
                snprintf(m, sizeof m, "Guitar is %s the stand", st ? "on" : "off");
                if (!st)
                    session_start = s_stand_since;
            }
            else if (!st)
            {
                session_start = s_stand_since;
                snprintf(m, sizeof m, "Practice session started: guitar taken off the stand");
            }
            else
            {
                int mins = session_start ? (int)((s_stand_since - session_start) / 60000000LL) : 0;
                snprintf(m, sizeof m, "Practice session ended: guitar back on the stand after %d min", mins);
            }
            announced_stand = st;
            discord_post(m);
        }

        if (!have_pkt && esp_timer_get_time() - last_nopkt_log > 10000000LL)
        {
            ESP_LOGW(TAG, "no ESP-NOW packets from the node yet (gateway channel must equal ESPNOW_CHANNEL on the node)");
            last_nopkt_log = esp_timer_get_time();
        }

        reading_t r;
        if (esp_timer_get_time() - last_upload >= UPLOAD_PERIOD_MS * 1000LL &&
            (xEventGroupGetBits(s_net) & NET_UP) &&
            xQueuePeek(s_latest, &r, 0) == pdTRUE)
        {
            bool fresh = last_pkt_time > 0 && esp_timer_get_time() - last_pkt_time < UPLOAD_PERIOD_MS * 1000LL;
            thingspeak_upload(&r, fresh ? &last_pkt : NULL);
            if (have_pkt)
                ESP_LOGI(TAG, "ESP-NOW delivery %lu / %lu packets", (unsigned long)received,
                         (unsigned long)(received + lost));
            last_upload = esp_timer_get_time();
        }
    }
}

void app_main(void)
{
    printf("\nTuneBot Gateway\n");
    s_latest = xQueueCreate(1, sizeof(reading_t));
    s_alerts = xQueueCreate(8, 160);
    s_packets = xQueueCreate(128, sizeof(tunebot_packet_t));
    s_net = xEventGroupCreate();
    xTaskCreatePinnedToCore(sensor_task, "sensors", 4096, NULL, 5, NULL, 1);
    xTaskCreatePinnedToCore(cloud_task, "cloud", 8192, NULL, 4, NULL, 0);
}
