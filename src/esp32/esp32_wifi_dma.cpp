#include "esp32/esp32_wifi_dma.h"
#include "esp/esp_wifi_frame.h"
#include "esp/esp_wifi_crypto.h"

namespace {
typedef esp32_wifi_dma::Registers Registers;
u32 reg(const Registers &r,u32 address)
{
    Registers::const_iterator it=r.find(address);return it==r.end()?0:it->second;
}
bool fail(std::string *error,const char *message){if(error)*error=message;return false;}
bool ram(u32 address,unsigned length)
{
    return address>=0x3ffae000u && u64(address)+length<=0x40000000ull;
}
bool descriptor(u32 address){return !(address&3) && ram(address,12);}
bool overlaps(u32 a,unsigned count,u32 b,unsigned size)
{
    return u64(a)<u64(b)+size && u64(b)<u64(a)+count;
}
struct Write {
    u32 address,before,after;unsigned size;
    Write(u32 a,u32 b,u32 v,unsigned s):address(a),before(b),after(v),size(s){}
};
bool apply(XtensaBus &bus,const std::vector<Write> &writes,std::string *error)
{
    for(size_t i=0;i<writes.size();++i) {
        const Write &w=writes[i];
        if(bus.write(w.address,w.size,w.after))continue;
        bool restored=true;
        while(i) {
            const Write &previous=writes[--i];
            if(!bus.write(previous.address,previous.size,previous.before))restored=false;
        }
        return fail(error,restored?"ESP32 Wi-Fi DMA write fault; transaction rolled back":
                    "ESP32 Wi-Fi DMA write fault; RAM rollback also failed");
    }
    return true;
}
bool legacy_frame(const Bytes &frame,std::string *error)
{
    if(frame.size()<10 || frame.size()>2048)
        return fail(error,"ESP32 Wi-Fi frame length is outside the supported legacy MAC bounds");
    const unsigned fc=u8(frame[0]),type=(fc>>2)&3,subtype=fc>>4;
    if((fc&3) || type==3 || (u8(frame[1])&3)==3 ||
       (type==1 && subtype<10))
        return fail(error,"ESP32 aggregate and nonlegacy Wi-Fi frames are unsupported");
    const unsigned header=type==1?((subtype==12 || subtype==13)?10:16):
        (type==2 && (subtype&8)?26:24);
    if(frame.size()<header)return fail(error,"ESP32 Wi-Fi frame is shorter than its MAC header");
    if(u8(frame[1])&0x40) {
        if(!esp_wifi_crypto::valid_protected_frame(frame))
            return fail(error,"invalid ESP32 Wi-Fi protected header");
    }
    if(type==2 && (subtype&8) && ((u8(frame[24])&0x80) || (u8(frame[1])&0x80)))
        return fail(error,"ESP32 Wi-Fi A-MSDU and HT-control formats are unsupported");
    return true;
}
}

namespace esp32_wifi_dma {
Esp8266WifiDma::ReceiveResult receive(XtensaBus &bus,Registers &r,const Bytes &frame,
    const Esp8266WifiDma::RxInfo &info,u64 now_us,std::string *error)
{
    typedef Esp8266WifiDma Dma;
    if(error)error->clear();
    if(!(reg(r,0x3ff73084)&0x80000000u))return Dma::RX_DISABLED;
    if(!legacy_frame(frame,error))return Dma::RX_INVALID;
    if(info.rate>15 || info.rate==4 || info.channel<1 || info.channel>14 ||
       info.rssi_dbm<-128 || info.rssi_dbm>31 || info.noise_floor_dbm<-128 || info.noise_floor_dbm>0) {
        fail(error,"unsupported legacy ESP32 Wi-Fi RX radio metadata");return Dma::RX_INVALID;
    }
    u32 desc=reg(r,0x3ff7308c);
    if(!descriptor(desc)) {
        const u32 last=reg(r,0x3ff73090);u32 next=0;
        if(descriptor(last) && bus.read(last+8,4,next,false) && descriptor(next))desc=next;
    }
    if(!descriptor(desc)) {fail(error,"no active aligned ESP32 RX DMA descriptor");return Dma::RX_NO_BUFFER;}
    u32 flags=0,buffer=0,next=0;
    if(!bus.read(desc,4,flags,false) || !bus.read(desc+4,4,buffer,false) || !bus.read(desc+8,4,next,false)) {
        fail(error,"ESP32 RX DMA descriptor memory fault");return Dma::RX_INVALID;
    }
    if(!(flags&0x80000000u))return Dma::RX_BUSY;
    if(!next)return Dma::RX_NO_BUFFER;
    if(!descriptor(next) || overlaps(desc,12,next,12)) {
        fail(error,"ESP32 RX DMA successor is invalid or overlaps its descriptor");return Dma::RX_INVALID;
    }
    const unsigned capacity=flags&4095,total=28u+(unsigned)frame.size()+4u;
    if(capacity<total)return Dma::RX_NO_BUFFER;
    if(!ram(buffer,capacity) || overlaps(buffer,total,desc,12) || overlaps(buffer,total,next,12)) {
        fail(error,"ESP32 RX DMA buffer is outside RAM or overlaps descriptors");return Dma::RX_INVALID;
    }
    const u32 a1_lo=u32(u8(frame[4]))|(u32(u8(frame[5]))<<8)|(u32(u8(frame[6]))<<16)|(u32(u8(frame[7]))<<24);
    const u32 a1_hi=u32(u8(frame[8]))|(u32(u8(frame[9]))<<8);
    const bool if0=(reg(r,0x3ff73024)&0x10000u)!=0,if1=(reg(r,0x3ff7302c)&0x10000u)!=0;
    u32 match=1u<<28;
    if(if1 && a1_lo==reg(r,0x3ff73008) && a1_hi==(reg(r,0x3ff7300c)&0xffffu))match=1u<<29;
    else if(if0 && a1_lo==reg(r,0x3ff73000) && a1_hi==(reg(r,0x3ff73004)&0xffffu))match=1u<<28;
    else if(if1 && ((u8(frame[0])&0xfcu)==0x40u || (u8(frame[0])&0xfcu)==0x00u ||
                   ((u8(frame[0])&0x0cu)==0x08u && (u8(frame[1])&3u)==1u)))match=1u<<29;
    else if(!if0 && if1)match=1u<<29;
    Bytes decrypted;
    const Bytes *data=&frame;
    if(u8(frame[1])&0x40) {
        esp_wifi_crypto::Failure failure;
        if(!esp_wifi_crypto::decrypt(r,esp_wifi_crypto::ESP32,match==(1u<<29)?1:0,
                                    frame,decrypted,error,&failure))
            return failure==esp_wifi_crypto::UNSUPPORTED || failure==esp_wifi_crypto::INVALID_HEADER?
                Dma::RX_INVALID:Dma::RX_FILTERED;
        data=&decrypted;
    }
    Bytes payload;payload.reserve(total);
    esp_wifi_frame::append_word(payload,u32(u8(info.rssi_dbm+96))|(info.rate<<8)|match);
    esp_wifi_frame::append_word(payload,0);
    esp_wifi_frame::append_word(payload,u32(now_us));
    for(unsigned i=0;i<3;++i)esp_wifi_frame::append_word(payload,0);
    const u32 fcs_length=(u32)frame.size()+4;
    esp_wifi_frame::append_word(payload,fcs_length|(fcs_length<<12));
    payload+=*data;esp_wifi_frame::append_word(payload,esp_wifi_frame::fcs(frame));
    std::vector<Write> writes;writes.reserve((total+3)/4+4);
    for(unsigned offset=0;offset<total;) {
        const u32 address=buffer+offset;const unsigned size=(address&3) || total-offset<4?1:4;
        u32 before=0,after=0;
        if(!bus.read(address,size,before,false)) {
            fail(error,"ESP32 RX DMA buffer memory fault");return Dma::RX_INVALID;
        }
        for(unsigned i=0;i<size;++i)after|=u32(u8(payload[offset+i]))<<(8*i);
        writes.push_back(Write(address,before,after,size));offset+=size;
    }
    /* Publish EOF only after the entire frame. Preserve software bits and
     * the size field; owner, EOF and the transferred length belong to DMA. */
    writes.push_back(Write(desc,flags,(flags&~0xc0fff000u)|(total<<12)|0x40000000u,4));
    if(!apply(bus,writes,error))return Dma::RX_INVALID;
    r[0x3ff73090]=r[0x3ff73094]=desc;r[0x3ff73098]=buffer;r[0x3ff7308c]=next;
    r[0xffff3004u]=reg(r,0xffff3004u)+1;r[0x3ff73c48]=reg(r,0x3ff73c48)|4;
    return Dma::RX_ACCEPTED;
}

static bool capture(XtensaBus &bus,const Registers &r,u32 queue_register,u32 control,
    Esp8266WifiDma::Frame &tx,std::string *error)
{
    if(error)error->clear();
    const unsigned queue=(0x3ff73d20u-queue_register)/8;
    if(queue_register<0x3ff73ce8 || queue_register>0x3ff73d20 ||
       ((0x3ff73d20-queue_register)&7) || (control&0xc0000000u)!=0xc0000000u)
        return fail(error,"invalid ESP32 Wi-Fi TX queue command");
    /* IDF v5.3.6 libpp mac_tx_set_plcp1 publishes the PSDU length in
     * bits11:0 and rate in bits16:12. ppProcTxSecFrame adds four bytes to
     * the final descriptor for the hardware-generated FCS, even without
     * encryption. Those reserved bytes are not MAC payload or input CRC. */
    const u32 plcp=reg(r,0x3ff74258-60*queue);
    const unsigned wire_length=plcp&4095,rate=(plcp>>12)&31;
    if(wire_length<14 || wire_length>2052)
        return fail(error,"ESP32 Wi-Fi TX PHY length is outside supported legacy MAC bounds");
    if((plcp&(1u<<25)) || rate>15 || rate==4)
        return fail(error,"ESP32 HT or unsupported Wi-Fi TX rate is not implemented");
    const unsigned frame_length=wire_length-4;unsigned transferred=0;
    const u32 first=0x3ff00000u|(control&0xfffffu);u32 current=first;
    Bytes frame;frame.reserve(frame_length);std::set<u32> visited;
    for(;;) {
        if(!descriptor(current))return fail(error,"ESP32 TX DMA descriptor is outside RAM or unaligned");
        if(!visited.insert(current).second || visited.size()>256)
            return fail(error,"ESP32 TX DMA chain cycles or exceeds 256 nodes");
        u32 flags=0,buffer=0,next=0;
        if(!bus.read(current,4,flags,false) || !bus.read(current+4,4,buffer,false) || !bus.read(current+8,4,next,false))
            return fail(error,"ESP32 TX DMA descriptor memory fault");
        if(!(flags&0x80000000u))return fail(error,"ESP32 TX DMA descriptor is not owned by hardware");
        const unsigned length=(flags>>12)&4095;
        if(!length || length>wire_length-transferred)
            return fail(error,"ESP32 TX DMA descriptor length exceeds the programmed PHY frame");
        if(!ram(buffer,length))return fail(error,"ESP32 TX DMA buffer extends outside RAM");
        const unsigned payload=std::min(length,frame_length-(unsigned)frame.size());
        for(unsigned offset=0;offset<payload;) {
            const unsigned size=((buffer+offset)&3) || payload-offset<4?1:4;u32 value=0;
            if(!bus.read(buffer+offset,size,value,false))return fail(error,"ESP32 TX DMA buffer memory fault");
            for(unsigned i=0;i<size;++i)frame+=char(value>>(8*i));
            offset+=size;
        }
        transferred+=length;
        /* TX fetches descriptors without returning RX-style ownership. The
         * IDF libpp hal_mac_txq_enable retry path re-arms the same chain via
         * the queue register, without changing descriptor flags. Clearing
         * owner here broke the second beacon in real OBK32 1.18.321. */
        if(flags&0x40000000u) {
            if(transferred!=wire_length)
                return fail(error,"ESP32 TX DMA EOF precedes the programmed PHY frame length");
            break;
        }
        if(transferred==wire_length)return fail(error,"ESP32 TX DMA frame has no EOF descriptor");
        if(!next)return fail(error,"ESP32 TX DMA chain terminates before EOF");
        current=next;
    }
    if(!legacy_frame(frame,error))return false;
    if(u8(frame[1])&0x40) {
        unsigned iface=0;
        if(!esp_wifi_crypto::transmit_interface(r,esp_wifi_crypto::ESP32,frame,iface))
            return fail(error,"ESP32 protected TX transmitter does not match an enabled MAC interface");
        if(!esp_wifi_crypto::encrypt(r,esp_wifi_crypto::ESP32,iface,frame,frame,error))return false;
    }
    tx=Esp8266WifiDma::Frame();tx.queue=queue;tx.rate=rate;tx.descriptor=first;tx.bytes=frame;
    const unsigned type=(u8(frame[0])>>2)&3,subtype=u8(frame[0])>>4;
    tx.ack_requested=!(u8(frame[4])&1u) && !(type==1 && (subtype==12 || subtype==13));
    if(type==2 && (subtype&8) && (u8(frame[24])&0x60)) {
        if((u8(frame[24])&0x60)!=0x20)
            return fail(error,"ESP32 Wi-Fi block-ACK exchange is unsupported");
        tx.ack_requested=false;
    }
    return true;
}

void Transmitter::reset()
{
    stage_=IDLE;deadline_=~u64(0);occupied_=0;queue_.clear();current_=Pending();
}

bool Transmitter::write(XtensaBus &bus,Registers &r,u32 address,u32 value,
    Dma::Air *air,u64 now,std::string *error)
{
    if(error)error->clear();
    if(address<0x3ff73ce8 || address>0x3ff73d20 || ((0x3ff73d20-address)&7))
        return fail(error,"invalid ESP32 Wi-Fi TX queue address");
    advance(r,air,now);
    const unsigned index=(0x3ff73d20-address)/8;
    if((value&0xc0000000u)!=0xc0000000u) {
        // Disabling a queue prevents its queued submission, but cannot undo
        // a frame already on the air or its eventual completion interrupt.
        for(std::deque<Pending>::iterator it=queue_.begin();it!=queue_.end();++it)
            if(it->frame.queue==index) {
                queue_.erase(it);occupied_&=~(1u<<index);break;
            }
        r[address]=value;return true;
    }
    if(occupied_&(1u<<index))return fail(error,"ESP32 Wi-Fi TX queue is already active");
    Pending pending;
    if(!capture(bus,r,address,value,pending.frame,error))return false;
    queue_.push_back(pending);occupied_|=1u<<index;
    r[address]=value;begin(r,now);return true;
}

void Transmitter::begin(Registers &r,u64 now)
{
    if(stage_!=IDLE || queue_.empty())return;
    current_=queue_.front();queue_.pop_front();stage_=ON_AIR;
    Dma::Frame &tx=current_.frame;tx.started=now*80;
    deadline_=now+esp_wifi_frame::airtime_us(tx.rate,(unsigned)tx.bytes.size());
    tx.air_finished=deadline_*80;
    tx.completed=(deadline_+(tx.ack_requested?10+esp_wifi_frame::airtime_us(tx.rate<8?0:11,10):0))*80;
    // IDF libpp hal_mac_deinit polls bit13 until the transmitter is idle.
    r[0x3ff73cb8]=reg(r,0x3ff73cb8)|0x2000u;
}

void Transmitter::finish(Registers &r,u64 now)
{
    const Dma::Frame &tx=current_.frame;const unsigned queue=tx.queue;
    const u32 address=0x3ff73d20u-8*queue;
    // A guest disable during transmission remains disabled after completion.
    r[address]=reg(r,address)&~0x40000000u;
    r[0x3ff73cc8]=reg(r,0x3ff73cc8)|(1u<<queue);
    /* IDF v5.3.6 libpp: hal_mac_get_txq_pmd reads this word and
     * lmacProcessTxComplete dispatches bits15:12: 0=success, 5=ACK timeout.
     * Bit25 is CBW40, NOT success; bit24 qualifies the received ACK RSSI.
     * No ACK RSSI measurement is available from Air, so both remain clear.
     * The guest's lmacProcessAckTimeout owns retry/rate-control policy. */
    r[0x3ff74270-60*queue]=tx.outcome==Dma::ACK_TIMEOUT?5u<<12:0;
    r[0x3ff73cb8]=reg(r,0x3ff73cb8)&~0x2000u;
    r[0xffff3000u]=reg(r,0xffff3000u)+1;r[0x3ff73c48]=reg(r,0x3ff73c48)|0x80u;
    occupied_&=~(1u<<queue);stage_=IDLE;deadline_=~u64(0);begin(r,now);
}

bool Transmitter::advance(Registers &r,Dma::Air *air,u64 now)
{
    bool completed=false;
    while(due(now)) {
        const u64 event=deadline_;
        if(stage_==ON_AIR) {
            Dma::Frame &tx=current_.frame;
            const bool acknowledged=air && air->transmit(tx);
            tx.outcome=tx.ack_requested && !acknowledged?Dma::ACK_TIMEOUT:Dma::SUCCESS;
            if(tx.ack_requested) {stage_=WAIT_ACK;deadline_=tx.completed/80;continue;}
        }
        finish(r,event);completed=true;
    }
    return completed;
}
}
