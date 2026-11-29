/* Real ESP-IDF controller/VHCI acceptance firmware. A marker is printed only
 * after the controller itself returns the matching successful HCI event.
 * Advertising additionally requires an external air observer. Scanning
 * requires a real controller report for a supplied external advertising PDU. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_bt.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static volatile unsigned expected_opcode,expected_size,complete,failed;
#ifdef BT_SMOKE_CONNECTABLE_ADVERTISING
static volatile unsigned connection_handle,connection_ready,connection_failed,acl_received;
static void connection_event(const uint8_t *data,unsigned size)
{
    static const uint8_t peer[6]={0x66,0x55,0x44,0x33,0x22,0x02};
    static const uint8_t payload[15]={11,0,0x40,0,'C','o','d','e','x','L','i','n','k','R','X'};
    if(size==22 && data[0]==4 && data[1]==0x3e && data[2]==19 && data[3]==1) {
        /* Real HCI LE Connection Complete, peripheral role, public peer,
         * 30ms interval, zero latency and2s supervision timeout. */
        const unsigned handle=data[5]|((unsigned)data[6]<<8);
        if(data[4] || handle>0xeff || data[7]!=1 || data[8]!=0 ||
           memcmp(data+9,peer,sizeof(peer)) || data[15]!=24 || data[16] ||
           data[17] || data[18] || data[19]!=200 || data[20] || data[21]>7) {
            connection_failed=1;return;
        }
        connection_handle=handle;connection_ready=1;
    } else if(size==7 && data[0]==4 && data[1]==5 && data[2]==4) {
        connection_failed=1;
    } else if(size==5+sizeof(payload) && data[0]==2 && connection_ready) {
        const unsigned handle_flags=data[1]|((unsigned)data[2]<<8);
        const unsigned length=data[3]|((unsigned)data[4]<<8);
        if((handle_flags&0xfff)==connection_handle && !(handle_flags&0xc000) &&
           length==sizeof(payload) && memcmp(data+5,payload,sizeof(payload))==0)
            ++acl_received;
    }
}
#endif
#ifdef BT_SMOKE_SCANNING
static volatile unsigned scan_reports;
static void scan_report(const uint8_t *data, unsigned size)
{
    /* H4 LE Meta Event / LE Advertising Report. Every report has its own
     * variable length; reject partial or unexpected records transactionally. */
    static const uint8_t address[6]={0x66,0x55,0x44,0x33,0x22,0x02};
#ifdef BT_SMOKE_ACTIVE_SCANNING
    static const uint8_t payload[9]={8,9,'C','o','d','e','x','S','R'};
    const unsigned event_type=4; /* SCAN_RSP, never an advertising report */
#else
    static const uint8_t payload[12]={2,1,6,8,9,'C','o','d','e','x','R','X'};
    const unsigned event_type=3;
#endif
    if(size<5 || data[0]!=4 || data[1]!=0x3e || data[2]+3u!=size || data[3]!=2)return;
    unsigned offset=5,matching=0;
    for(unsigned i=0;i<data[4];++i) {
        if(offset+10>size)return;
        const unsigned length=data[offset+8];
        if(length+10>size-offset)return;
        if(data[offset]==event_type && data[offset+1]==0 &&
           memcmp(data+offset+2,address,sizeof(address))==0 &&
           length==sizeof(payload) && memcmp(data+offset+9,payload,sizeof(payload))==0 &&
           (int8_t)data[offset+9+length]<0 && (int8_t)data[offset+9+length]>-100)
            ++matching;
        offset+=length+10;
    }
    if(offset==size)scan_reports+=matching;
}
#endif
static void can_send(void) {}
static int receive(uint8_t *data,uint16_t size)
{
#ifdef BT_SMOKE_CONNECTABLE_ADVERTISING
    connection_event(data,size);
#endif
#ifdef BT_SMOKE_SCANNING
    scan_report(data,size);
#endif
    if(size<7 || data[0]!=4 || data[1]!=0x0e || data[2]+3u!=size)return 0;
    const unsigned opcode=data[4]|((unsigned)data[5]<<8);
    if(opcode!=expected_opcode)return 0;
    if(data[6]) {failed=1;return 0;}
    if(size==expected_size)complete=1;
    return 0;
}
static const esp_vhci_host_callback_t callbacks={can_send,receive};
static int command(unsigned opcode,const uint8_t *parameters,unsigned length,unsigned response_size)
{
    uint8_t packet[259]={1,(uint8_t)opcode,(uint8_t)(opcode>>8),0};
    if(length>255)return 0;
    packet[3]=(uint8_t)length;
    if(length)memcpy(packet+4,parameters,length);
#if CONFIG_BTDM_CTRL_MODEM_SLEEP
    /* Let the controller idle before each host command, exercising a real
     * sleep/wakeup transition rather than only the initial ready state. */
    vTaskDelay(pdMS_TO_TICKS(100));
#endif
    for(unsigned wait=0;wait<500 && !esp_vhci_host_check_send_available();++wait)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!esp_vhci_host_check_send_available())return 0;
    expected_opcode=opcode;expected_size=response_size;complete=failed=0;
    esp_vhci_host_send_packet(packet,length+4);
    for(unsigned wait=0;wait<500 && !complete && !failed;++wait)vTaskDelay(pdMS_TO_TICKS(10));
    return complete && !failed;
}
void app_main(void)
{
    puts("BT_SMOKE_START");
    esp_err_t result=nvs_flash_init();
    if(result!=ESP_OK){printf("BT_SMOKE_FAIL nvs %d\n",result);return;}
    esp_bt_controller_config_t config=BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    result=esp_bt_controller_init(&config);
    if(result!=ESP_OK){printf("BT_SMOKE_FAIL init %d\n",result);return;}
    puts("BT_CONTROLLER_INITIALIZED");
#if CONFIG_BTDM_CTRL_MODE_BTDM
    puts("BT_SMOKE_MODE_BTDM");
    result=esp_bt_controller_enable(ESP_BT_MODE_BTDM);
#elif CONFIG_BTDM_CTRL_MODE_BR_EDR_ONLY
    puts("BT_SMOKE_MODE_CLASSIC");
    result=esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
#else
    puts("BT_SMOKE_MODE_BLE");
    result=esp_bt_controller_enable(ESP_BT_MODE_BLE);
#endif
    if(result!=ESP_OK){printf("BT_SMOKE_FAIL enable %d\n",result);return;}
    puts("BT_CONTROLLER_ENABLED");
#if CONFIG_BTDM_CTRL_MODEM_SLEEP
    puts("BT_SMOKE_MODEM_SLEEP_ENABLED");
#endif
    result=esp_vhci_host_register_callback(&callbacks);
    if(result!=ESP_OK){printf("BT_SMOKE_FAIL callback %d\n",result);return;}
    if(!command(0x0c03,0,0,7)){puts("BT_SMOKE_FAIL reset event");return;}
    puts("BT_HCI_RESET_OK");
    if(!command(0x1001,0,0,15)){puts("BT_SMOKE_FAIL version event");return;}
    puts("BT_HCI_VERSION_OK");
#ifdef BT_SMOKE_ADVERTISING
    /* Legacy nonconnectable advertising at 100ms on all three primary
     * channels. A successful HCI response proves command acceptance only;
     * an air observer must independently validate actual emitted packets. */
#ifdef BT_SMOKE_CONNECTABLE_ADVERTISING
    static const uint8_t parameters[15]={0xa0,0,0xa0,0,0,0,0,0,0,0,0,0,0,7,0};
    static const uint8_t event_mask[8]={1,0,0,0,0,0,0,0};
    static const uint8_t general_mask[8]={0x10,0,0,0,0,0,0,0x20};
    if(!command(0x0c01,general_mask,sizeof(general_mask),7)){puts("BT_SMOKE_FAIL event mask");return;}
    if(!command(0x2001,event_mask,sizeof(event_mask),7)){puts("BT_SMOKE_FAIL LE event mask");return;}
#else
    static const uint8_t parameters[15]={0xa0,0,0xa0,0,3,0,0,0,0,0,0,0,0,7,0};
#endif
    static const uint8_t data[32]={12,2,1,6,8,9,'C','o','d','e','x','B','T'};
    static const uint8_t enable=1;
    if(!command(0x2006,parameters,sizeof(parameters),7)){puts("BT_SMOKE_FAIL advertising parameters");return;}
    if(!command(0x2008,data,sizeof(data),7)){puts("BT_SMOKE_FAIL advertising data");return;}
    if(!command(0x200a,&enable,1,7)){puts("BT_SMOKE_FAIL advertising enable");return;}
    puts("BT_ADV_COMMAND_ACCEPTED");
#ifdef BT_SMOKE_CONNECTABLE_ADVERTISING
    for(unsigned wait=0;wait<500 && !connection_ready && !connection_failed;++wait)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!connection_ready || connection_failed){puts("BT_SMOKE_FAIL LE connection");return;}
    puts("BT_CONNECTION_EVENT_OK");
    for(unsigned wait=0;wait<500 && acl_received<12 && !connection_failed;++wait)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(acl_received<12 || connection_failed){puts("BT_SMOKE_FAIL LE ACL reception");return;}
    /* The external observer must also verify this echo reaches the air.
     * This marker alone only certifies real incoming HCI ACL data. */
    uint8_t echo[20]={2,0,0x20,15,0,11,0,0x40,0,'C','o','d','e','x','L','i','n','k','T','X'};
    echo[1]=(uint8_t)connection_handle;echo[2]|=(uint8_t)(connection_handle>>8);
    for(unsigned wait=0;wait<500 && !esp_vhci_host_check_send_available();++wait)
        vTaskDelay(pdMS_TO_TICKS(10));
    if(!esp_vhci_host_check_send_available()){puts("BT_SMOKE_FAIL LE ACL transmit");return;}
    esp_vhci_host_send_packet(echo,sizeof(echo));
    puts("BT_CONNECTION_ACL_OK");
#endif
#endif
#ifdef BT_SMOKE_SCANNING
    /* Scan for100ms interval/window on the public address. HCI filtering
     * is disabled. Twelve reports exceed the eight-entry hardware RX ring
     * and require the real SDK to recycle descriptors before passing. */
    static const uint8_t event_mask[8]={2,0,0,0,0,0,0,0};
    static const uint8_t general_mask[8]={0,0,0,0,0,0,0,0x20};
#ifdef BT_SMOKE_ACTIVE_SCANNING
    static const uint8_t parameters[7]={1,0xa0,0,0xa0,0,0,0};
#else
    static const uint8_t parameters[7]={0,0xa0,0,0xa0,0,0,0};
#endif
    static const uint8_t enable[2]={1,0};
    if(!command(0x0c01,general_mask,sizeof(general_mask),7)){puts("BT_SMOKE_FAIL event mask");return;}
    if(!command(0x2001,event_mask,sizeof(event_mask),7)){puts("BT_SMOKE_FAIL LE event mask");return;}
    if(!command(0x200b,parameters,sizeof(parameters),7)){puts("BT_SMOKE_FAIL scan parameters");return;}
    if(!command(0x200c,enable,sizeof(enable),7)){puts("BT_SMOKE_FAIL scan enable");return;}
    puts("BT_SCAN_COMMAND_ACCEPTED");
    for(unsigned wait=0;wait<500 && scan_reports<12;++wait)vTaskDelay(pdMS_TO_TICKS(10));
    if(scan_reports<12){puts("BT_SMOKE_FAIL scan reports");return;}
#ifdef BT_SMOKE_ACTIVE_SCANNING
    puts("BT_ACTIVE_SCAN_REPORT_OK");
#else
    puts("BT_SCAN_REPORT_OK");
#endif
#endif
    for(;;)vTaskDelay(pdMS_TO_TICKS(1000));
}
