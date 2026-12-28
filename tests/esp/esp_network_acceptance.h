#ifndef BK_TEST_ESP_NETWORK_ACCEPTANCE_H
#define BK_TEST_ESP_NETWORK_ACCEPTANCE_H
#include "esp/esp_machine.h"
#include "esp/esp_wifi_receiver.h"
#include "esp/esp_acceptance.h"
#include "netstack.h"
#include "wifipeer.h"
#include <stdio.h>

/* Use the same offline station and IP stack as the CLI. No fabricated guest
 * replies, direct RAM writes or real network connections are involved. */
class EspNetworkAcceptance:public Esp8266WifiDma::Air {
    EspMachine &machine_;
    EspWifiReceiver receiver_;
    WifiPeer *peer_;
    EspNetworkProgress progress_;
    unsigned resets_;
    u64 last_us_;
    std::string error_;
    bool encrypted_;
    static u64 now(void *context) {
        return static_cast<EspNetworkAcceptance *>(context)->machine_.elapsed_us();
    }
    static void log(void *,const std::string &message) {printf("%s\n",message.c_str());fflush(stdout);}
    static void inject(void *context,const Bytes &frame,int) {
        EspNetworkAcceptance &self=*static_cast<EspNetworkAcceptance *>(context);
        Esp8266WifiDma::RxInfo info;info.rate=11;info.channel=self.peer_->channel();info.rssi_dbm=-40;
        std::string error;
        if(self.receiver_.enqueue(frame,info,&error)==Esp8266WifiDma::RX_INVALID)
            self.error_=error.empty()?"Wi-Fi network peer RX was invalid":error;
    }
public:
    explicit EspNetworkAcceptance(EspMachine &machine,const std::string &passphrase=std::string()):machine_(machine),receiver_(machine),peer_(0),
        resets_(machine.reset_count()),last_us_(machine.elapsed_us()),encrypted_(!passphrase.empty()) {
        netstack::NetConfig config;config.mac=Bytes("\x02\x00\x00\x00\x00\x01",6);
        config.gateway=false;config.http_gets.push_back("/");
        netstack::NetStack *net=new netstack::NetStack(config,&log,this);
        // Allow radio turnaround after the guest's longest legacy ACK window.
        peer_=new WifiPeer(config.mac,net,&inject,this,&log,this,"sta","",1,"",&now,this,500,passphrase);
        peer_->set_air_encryption(true);
        if(!machine_.set_wifi_air(this))error_="could not attach the Wi-Fi network peer";
    }
    ~EspNetworkAcceptance() {machine_.set_wifi_air(0);delete peer_;}
    bool transmit(const Esp8266WifiDma::Frame &frame) {
        receiver_.transmitted(frame);
        peer_->on_device_tx(frame.bytes);return peer_->acknowledges(frame.bytes);
    }
    bool http_ok() const {
        const std::vector<netstack::HttpReply> &replies=peer_->net->http_replies();
        for(size_t i=0;i<replies.size();++i)
            if(replies[i].path=="/" && replies[i].complete &&
               EspNetworkProgress::successful_http(replies[i].status))return true;
        return false;
    }
    void observe() {
        const u64 us=machine_.elapsed_us();
        if(machine_.reset_count()!=resets_ || us<last_us_) {
            error_="guest reset during Wi-Fi network acceptance";return;
        }
        last_us_=us;
        peer_->tick(machine_.instructions());
        progress_.observe(peer_->connected(),peer_->net->dhcp_bound(),
            peer_->net->ping_replies()>0,http_ok(),machine_.instructions(),us);
    }
    bool failed() const {return !error_.empty() || !receiver_.error().empty();}
    const std::string &error() const {return error_.empty()?receiver_.error():error_;}
    bool complete() const {
        return !failed() && machine_.reset_count()==resets_ && peer_->connected() && peer_->net->dhcp_bound() &&
            progress_.complete(machine_.instructions(),machine_.elapsed_us()) &&
            (!encrypted_ || (peer_->encrypted_tx()>0 && peer_->encrypted_rx()>0));
    }
    void report(const char *label) const {
        printf("[wifi-network] %s: associated=%s dhcp=%s ip=%s ping_replies=%d http=%s continued=%s tx=%llu rx=%llu pending=%u dropped=%llu ccmp_tx=%llu ccmp_rx=%llu\n",
            label,peer_->connected()?"yes":"no",peer_->net->dhcp_bound()?"yes":"no",netstack::ip2str(peer_->net->ip).c_str(),
            peer_->net->ping_replies(),http_ok()?"yes":"no",complete()?"yes":"no",
            (unsigned long long)machine_.wifi_transmissions(),(unsigned long long)machine_.wifi_receptions(),
            (unsigned)receiver_.pending(),(unsigned long long)receiver_.dropped(),
            (unsigned long long)peer_->encrypted_tx(),(unsigned long long)peer_->encrypted_rx());
    }
private:
    EspNetworkAcceptance(const EspNetworkAcceptance &);
    EspNetworkAcceptance &operator=(const EspNetworkAcceptance &);
};
#endif
