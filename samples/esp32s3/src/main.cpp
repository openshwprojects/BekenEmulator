#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#if __has_include("wifi_config.h")
#include "wifi_config.h"
#else
#include "wifi_config.example.h"
#endif

void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println("ESP32S3_SAMPLE_START");

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false);
    Serial.printf("Connecting to %s\n", SAMPLE_WIFI_SSID);
    WiFi.begin(SAMPLE_WIFI_SSID, SAMPLE_WIFI_PASSWORD);

    const uint32_t started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 30000) {
        delay(250);
    }
    if (WiFi.status() != WL_CONNECTED) {
        Serial.printf("ESP32S3_WIFI_FAILED status=%d\n", WiFi.status());
        return;
    }
    Serial.printf("ESP32S3_WIFI_CONNECTED ip=%s\n", WiFi.localIP().toString().c_str());

    WiFiClientSecure tls;
    // Smoke test only: encrypted HTTPS, without server certificate validation.
    // For a real application, use setCACert() with the server's trusted root
    // and synchronize the clock before connecting.
    tls.setInsecure();
    tls.setHandshakeTimeout(15);
    HTTPClient https;
    https.setConnectTimeout(10000);
    https.setTimeout(10000);
    Serial.printf("ESP32S3_HTTPS_GET %s\n", SAMPLE_HTTPS_URL);
    if (!https.begin(tls, SAMPLE_HTTPS_URL)) {
        Serial.println("ESP32S3_HTTPS_FAILED begin");
        return;
    }
    const int status = https.GET();
    if (status > 0) {
        Serial.printf("ESP32S3_HTTPS_STATUS %d\n", status);
        // Stream the response rather than allocating the entire body in RAM.
        const int bytes = https.writeToStream(&Serial);
        Serial.println();
        if (status == HTTP_CODE_OK && bytes > 0) {
            Serial.printf("ESP32S3_HTTPS_OK bytes=%d\n", bytes);
        } else {
            Serial.printf("ESP32S3_HTTPS_FAILED status=%d body_result=%d\n", status, bytes);
        }
    } else {
        Serial.printf("ESP32S3_HTTPS_FAILED %s\n", HTTPClient::errorToString(status).c_str());
    }
    https.end();
}

void loop() {
    delay(1000); // One request per boot.
}
