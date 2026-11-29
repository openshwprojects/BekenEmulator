/* Exercise the installed ESP-IDF Wi-Fi driver, WPA2 and HTTP stack. Only a
 * real incoming HTTP request can emit the acceptance marker. The fixed PSK
 * is a public test credential; this fixture never connects to the internet. */
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#ifdef WIFI_SMOKE_STATION
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#define TEST_SSID "CodexESP32"
#define TEST_PSK "codex-test-123"

#ifdef WIFI_SMOKE_STATION
static volatile uint32_t station_address;
static void station_event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    (void)arg;
    if(base==WIFI_EVENT && id==WIFI_EVENT_STA_START) {
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else if(base==WIFI_EVENT && id==WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event=data;
        station_address=0;
        printf("WIFI_STA_DISCONNECTED reason=%u\n",(unsigned)event->reason);
        fflush(stdout);
    } else if(base==IP_EVENT && id==IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event=data;
        station_address=event->ip_info.ip.addr;
        printf("WIFI_STA_GOT_IP " IPSTR "\n",IP2STR(&event->ip_info.ip));
        fflush(stdout);
    }
}
#endif

static esp_err_t index_get(httpd_req_t *request)
{
    static const char body[] = "ESP32 SDK Wi-Fi HTTP response\n";
    esp_err_t result = httpd_resp_set_type(request, "text/plain");
    if (result == ESP_OK)
        result = httpd_resp_send(request, body, sizeof(body) - 1);
    if (result == ESP_OK) {
#ifdef WIFI_SMOKE_OPEN
        puts("WIFI_OPEN_HTTP_SERVED");
#else
        puts("WIFI_WPA2_HTTP_SERVED");
#endif
        fflush(stdout);
    }
    return result;
}

void app_main(void)
{
    esp_err_t result = nvs_flash_init();
    if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(result);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
#ifdef WIFI_SMOKE_STATION
    esp_netif_t *interface = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,&station_event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,&station_event,NULL));
#else
    esp_netif_t *interface = esp_netif_create_default_wifi_ap();
#endif
    ESP_ERROR_CHECK(interface ? ESP_OK : ESP_ERR_NO_MEM);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    wifi_config_t config = {0};
#ifdef WIFI_SMOKE_STATION
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    memcpy(config.sta.ssid,TEST_SSID,sizeof(TEST_SSID)-1);
#ifndef WIFI_SMOKE_OPEN
    memcpy(config.sta.password,TEST_PSK,sizeof(TEST_PSK)-1);
    config.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
#endif
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&config));
    ESP_ERROR_CHECK(esp_wifi_set_protocol(WIFI_IF_STA,WIFI_PROTOCOL_11B|WIFI_PROTOCOL_11G));
#else
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    memcpy(config.ap.ssid, TEST_SSID, sizeof(TEST_SSID) - 1);
    config.ap.ssid_len = sizeof(TEST_SSID) - 1;
    config.ap.channel = 1;
    config.ap.max_connection = 1;
    config.ap.beacon_interval = 100;
#ifdef WIFI_SMOKE_OPEN
    config.ap.authmode = WIFI_AUTH_OPEN;
#else
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    memcpy(config.ap.password, TEST_PSK, sizeof(TEST_PSK) - 1);
#endif
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &config));
    /* Start with the existing 2.4 GHz legacy PHY transport; HT is tested
     * separately from this WPA2-CCMP driver/key-RAM fixture. */
    ESP_ERROR_CHECK(esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G));
#endif
    ESP_ERROR_CHECK(esp_wifi_start());
#ifdef WIFI_SMOKE_STATION
    while(!station_address)vTaskDelay(pdMS_TO_TICKS(100));
#endif
    httpd_handle_t server = NULL;
    httpd_config_t http = HTTPD_DEFAULT_CONFIG();
    ESP_ERROR_CHECK(httpd_start(&server, &http));
    const httpd_uri_t index = {.uri = "/", .method = HTTP_GET, .handler = index_get};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &index));
#if defined(WIFI_SMOKE_STATION) && defined(WIFI_SMOKE_OPEN)
    puts("WIFI_OPEN_STA_READY");
#elif defined(WIFI_SMOKE_STATION)
    puts("WIFI_WPA2_STA_READY");
#elif defined(WIFI_SMOKE_OPEN)
    puts("WIFI_OPEN_AP_READY");
#else
    puts("WIFI_WPA2_AP_READY");
#endif
    fflush(stdout);
}
