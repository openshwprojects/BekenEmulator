#include "esp/esp_wifi_receiver.h"
#include "esp/esp_wifi_frame.h"
#include <algorithm>

namespace {
u64 later(u64 now,u64 delay) {return now>~u64(0)-delay?~u64(0):now+delay;}
unsigned difs(unsigned rate) {return rate<8?50:28;}
unsigned spacing(const Bytes &frame,const EspWifiRxQueue::Info &info)
{
    unsigned duration=esp_wifi_frame::airtime_us(info.rate,(unsigned)frame.size())+difs(info.rate);
    const unsigned fc=u8(frame[0]),type=(fc>>2)&3,subtype=fc>>4;
    if(!(u8(frame[4])&1) && !(type==1 && (subtype==12 || subtype==13)))
        duration+=10+esp_wifi_frame::airtime_us(info.rate<8?0:11,10);
    return duration;
}
}
EspWifiRxQueue::EspWifiRxQueue(Target &target):target_(target) {reset(0);}
void EspWifiRxQueue::reset(u64 now)
{
    frames_.clear();bytes_=0;available_=deadline_=now;received_=dropped_=0;error_.clear();
}
void EspWifiRxQueue::pop() {bytes_-=frames_.front().bytes.size();frames_.pop_front();}
EspWifiRxQueue::Result EspWifiRxQueue::enqueue(const Bytes &bytes,const Info &info,u64 now,std::string *error)
{
    if(error)error->clear();
    if(info.rate>15 || info.rate==4 || info.channel<1 || info.channel>14 ||
       info.rssi_dbm<-128 || info.rssi_dbm>31 || info.noise_floor_dbm<-128 ||
       info.noise_floor_dbm>0 || bytes.size()<10 || bytes.size()>4091 ||
       now>~u64(0)-MAX_WAIT_US) {
        error_="Invalid legacy Wi-Fi peer frame or radio metadata";
        if(error)*error=error_;
        ++dropped_;return Esp8266WifiDma::RX_INVALID;
    }
    const Result filtered=target_.filter(info);
    if(filtered!=Esp8266WifiDma::RX_ACCEPTED) {++dropped_;return filtered;}
    if(frames_.size()>=MAX_FRAMES || bytes.size()>MAX_BYTES-bytes_) {
        ++dropped_;return Esp8266WifiDma::RX_NO_BUFFER;
    }
    Frame frame;frame.bytes=bytes;frame.info=info;frame.expires=now+MAX_WAIT_US;
    const bool empty=frames_.empty();frames_.push_back(frame);bytes_+=bytes.size();
    if(empty)deadline_=std::max(available_,later(now,difs(info.rate)));
    return Esp8266WifiDma::RX_ACCEPTED;
}
void EspWifiRxQueue::hold_until(u64 until)
{
    available_=std::max(available_,until);
    if(!frames_.empty())deadline_=std::max(deadline_,available_);
}
bool EspWifiRxQueue::next_event_us(u64 &deadline) const
{
    if(frames_.empty())return false;
    deadline=std::min(deadline_,frames_.front().expires);return true;
}
void EspWifiRxQueue::advance(u64 now)
{
    while(!frames_.empty()) {
        const Frame &frame=frames_.front();
        Result result=target_.filter(frame.info);
        if(result==Esp8266WifiDma::RX_ACCEPTED && now<frame.expires) {
            if(now<deadline_)return;
            std::string reason;
            result=target_.receive(frame.bytes,frame.info,&reason);
            /* A missing key or failed authentication is an ordinary RF
             * drop. Only RX_INVALID denotes a broken host/descriptor
             * contract; its diagnostic must remain fatal to the caller. */
            if(result==Esp8266WifiDma::RX_INVALID)
                error_=reason.empty()?"Wi-Fi peer RX was invalid":reason;
            if(result==Esp8266WifiDma::RX_BUSY) {deadline_=later(now,RETRY_US);return;}
            if(result!=Esp8266WifiDma::RX_INVALID)
                available_=later(now,spacing(frame.bytes,frame.info));
            if(result==Esp8266WifiDma::RX_ACCEPTED) {
                ++received_;
            } else ++dropped_;
        } else ++dropped_;
        pop();deadline_=std::max(now,available_);
        if(result==Esp8266WifiDma::RX_INVALID)return;
    }
}
EspWifiReceiver::EspWifiReceiver(EspMachine &machine):machine_(machine),queue_(*this)
{machine_.attach_clocked_device(&queue_);}
EspWifiReceiver::~EspWifiReceiver() {machine_.detach_clocked_device(&queue_);}
EspWifiRxQueue::Result EspWifiReceiver::filter(const EspWifiRxQueue::Info &info)
{
    EspMachine::WifiRadioState state;
    if(!machine_.wifi_radio_state(state) || !state.rx_ready())return Esp8266WifiDma::RX_DISABLED;
    return state.channel==info.channel?Esp8266WifiDma::RX_ACCEPTED:Esp8266WifiDma::RX_FILTERED;
}
EspWifiRxQueue::Result EspWifiReceiver::receive(const Bytes &frame,const EspWifiRxQueue::Info &info,std::string *error)
{return machine_.receive_wifi(frame,info,error);}
EspWifiRxQueue::Result EspWifiReceiver::enqueue(const Bytes &frame,const EspWifiRxQueue::Info &info,std::string *error)
{return queue_.enqueue(frame,info,machine_.elapsed_us(),error);}
void EspWifiReceiver::transmitted(const Esp8266WifiDma::Frame &frame)
{
    /* Air callbacks run after TX airtime but may precede its ACK window. */
    queue_.hold_until(later(std::max(machine_.elapsed_us(),frame.completed/80),difs(frame.rate)));
}
