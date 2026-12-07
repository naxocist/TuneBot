#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_log.h"
#include "secrets.h"
#include "ota.h"

#define TOKEN_HEADER "X-OTA-Token"
#define CHUNK_SIZE 1024
#define REBOOT_DELAY_MS 500

static const char *TAG = "ota";

static bool has_valid_token(httpd_req_t *req)
{
    char token[64];
    return httpd_req_get_hdr_value_str(req, TOKEN_HEADER, token, sizeof token) == ESP_OK &&
           strcmp(token, OTA_TOKEN) == 0;
}

static bool receive_image(httpd_req_t *req, esp_ota_handle_t ota)
{
    static char chunk[CHUNK_SIZE];
    int remaining = req->content_len;
    while (remaining > 0)
    {
        int got = httpd_req_recv(req, chunk, remaining < CHUNK_SIZE ? remaining : CHUNK_SIZE);
        if (got == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (got <= 0 || esp_ota_write(ota, chunk, got) != ESP_OK)
            return false;
        remaining -= got;
    }
    return true;
}

static esp_err_t handle_update(httpd_req_t *req)
{
    if (!has_valid_token(req))
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "wrong " TOKEN_HEADER);

    const esp_partition_t *spare = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t ota;
    if (esp_ota_begin(spare, req->content_len, &ota) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "cannot start update");

    ESP_LOGI(TAG, "receiving firmware update, %d bytes, into partition %s", req->content_len, spare->label);
    if (!receive_image(req, ota))
    {
        esp_ota_abort(ota);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "upload interrupted");
    }
    if (esp_ota_end(ota) != ESP_OK || esp_ota_set_boot_partition(spare) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not a valid firmware image");

    httpd_resp_sendstr(req, "updated, rebooting\n");
    ESP_LOGI(TAG, "firmware update written to partition %s, rebooting", spare->label);
    vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
    esp_restart();
    return ESP_OK;
}

void ota_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server;
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));

    httpd_uri_t update = {.uri = "/update", .method = HTTP_POST, .handler = handle_update};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &update));
    ESP_LOGI(TAG, "firmware %s running from partition %s, send updates to http://<gateway-ip>/update", firmware_version(),
             esp_ota_get_running_partition()->label);
}

const char *firmware_version(void)
{
    return esp_app_get_description()->version;
}
