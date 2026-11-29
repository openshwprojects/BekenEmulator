/* Full installed Arduino/NONOSSDK Wi-Fi stack. These are public fixture
 * credentials; the AP never connects to a real network. */
#include <Arduino.h>
#include <ESP8266WiFi.h>

static WiFiServer server(80);
static WiFiClient client;
static unsigned received;
static unsigned terminator;
static unsigned long opened;
static char method[5];

#ifdef CODEX_WPA2_STA_FIXTURE
static WiFiEventHandler disconnected;
static WiFiEventHandler got_ip;

void setup()
{
    Serial.begin(115200);
    WiFi.persistent(false);
    disconnected=WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected &event) {
        Serial.printf("WIFI_WPA2_STA_DISCONNECTED reason=%u\n",unsigned(event.reason));
    });
    got_ip=WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP &event) {
        server.begin();
        Serial.printf("WIFI_WPA2_STA_READY ip=%s\n",event.ip.toString().c_str());
    });
    if(!WiFi.mode(WIFI_STA) || !WiFi.setPhyMode(WIFI_PHY_MODE_11G) ||
       !WiFi.setSleepMode(WIFI_NONE_SLEEP)) {
        Serial.println("WIFI_WPA2_STA_FAILED");return;
    }
    WiFi.begin("CodexESP8266", "codex-test-123", 1);
}
#else
void setup()
{
    Serial.begin(115200);
    WiFi.persistent(false);
    if(!WiFi.mode(WIFI_AP) || !WiFi.setPhyMode(WIFI_PHY_MODE_11G) ||
       !WiFi.softAP("CodexESP8266", "codex-test-123", 1, false, 1)) {
        Serial.println("WIFI_WPA2_AP_FAILED");return;
    }
    server.begin();
    Serial.println("WIFI_WPA2_AP_READY");
}
#endif

void loop()
{
    if(!client) {
        client=server.accept();
        if(!client) {delay(1);return;}
        client.setTimeout(2000);client.setNoDelay(true);
        received=terminator=0;opened=millis();
        memset(method,0,sizeof(method));
    }
    if(millis()-opened>2000 || received>=1024) {client.stop();return;}
    while(client.available()) {
        const int byte=client.read();if(byte<0)break;
        if(received<4)method[received]=char(byte);
        ++received;
        static const char end[]="\r\n\r\n";
        terminator=byte==end[terminator]?terminator+1:byte=='\r'?1:0;
        if(terminator==4) {
            static const char body[]="ESP8266 SDK Wi-Fi HTTP response\n";
            char header[128];
            const int size=snprintf(header,sizeof(header),"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                "Content-Length: %u\r\nConnection: close\r\n\r\n",unsigned(sizeof(body)-1));
            if(!memcmp(method,"GET ",4) && size>0 && unsigned(size)<sizeof(header) &&
               client.write(header,size)==unsigned(size) &&
               client.write(body,sizeof(body)-1)==sizeof(body)-1 && client.flush(2000))
                Serial.println("WIFI_WPA2_HTTP_SERVED");
            client.stop();return;
        }
        if(received>=1024) {client.stop();return;}
    }
    delay(1);
}
