#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>
#include "ap_page.h"

#if __has_include("ap_config.h")
#include "ap_config.h"
#else
#include "ap_config.example.h"
#endif

WebServer server(80);
bool outputOn = false;
uint32_t counter = 0;

static void sendState() {
    char body[192];
    snprintf(body, sizeof(body),
             "{\"output\":%s,\"counter\":%lu,\"pin\":%u,\"clients\":%u,\"uptime_ms\":%lu}",
             outputOn ? "true" : "false", static_cast<unsigned long>(counter),
             SAMPLE_OUTPUT_PIN, WiFi.softAPgetStationNum(),
             static_cast<unsigned long>(millis()));
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", body);
}

void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println("ESP32S3_AP_SAMPLE_START");
    pinMode(SAMPLE_OUTPUT_PIN, OUTPUT);
    digitalWrite(SAMPLE_OUTPUT_PIN, LOW);
    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    const IPAddress address(192, 168, 4, 1);
    if (!WiFi.softAPConfig(address, address, IPAddress(255, 255, 255, 0)) ||
        !WiFi.softAP(SAMPLE_AP_SSID, SAMPLE_AP_PASSWORD, SAMPLE_AP_CHANNEL)) {
        Serial.println("ESP32S3_AP_FAILED start");
        return;
    }

    server.on("/", HTTP_GET, []() {
        server.sendHeader("Cache-Control", "no-store");
        server.send_P(200, "text/html; charset=utf-8", AP_PAGE);
        Serial.println("ESP32S3_AP_PAGE_SERVED");
    });
    server.on("/api/state", HTTP_GET, sendState);
    server.on("/api/output", HTTP_POST, []() {
        const String value = server.arg("value");
        if (value != "on" && value != "off") {
            server.send(400, "text/plain", "value must be on or off");
            return;
        }
        outputOn = value == "on";
        digitalWrite(SAMPLE_OUTPUT_PIN, outputOn ? HIGH : LOW);
        Serial.printf("ESP32S3_AP_OUTPUT %s\n", outputOn ? "ON" : "OFF");
        sendState();
    });
    server.on("/api/counter", HTTP_POST, []() {
        const String action = server.arg("action");
        if (action == "increment") ++counter;
        else if (action == "reset") counter = 0;
        else {
            server.send(400, "text/plain", "action must be increment or reset");
            return;
        }
        Serial.printf("ESP32S3_AP_COUNTER %lu\n", static_cast<unsigned long>(counter));
        sendState();
    });
    server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
    server.begin();
    Serial.printf("ESP32S3_AP_READY ssid=%s ip=%s\n", SAMPLE_AP_SSID,
                  WiFi.softAPIP().toString().c_str());
    Serial.println("ESP32S3_AP_HTTP_READY port=80");
}

void loop() {
    server.handleClient();
    delay(2);
}
