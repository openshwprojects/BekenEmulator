#include "esp32/esp32_ble_radio.h"

namespace esp32_ble_radio {
namespace {
const u32 EM=0x3ffb0000u,EM_SIZE=0x10000u;
u32 stored(const Registers &r,u32 a) {
    Registers::const_iterator i=r.find(a);return i==r.end()?0:i->second;
}
bool load(XtensaBus &bus,u32 offset,unsigned size,u32 &value,std::string &error) {
    if(offset>=EM_SIZE || size>EM_SIZE-offset ||
       (size>1 && (offset&(size-1)))) {
        error="ESP32 BLE exchange-memory pointer is out of range or misaligned";return false;
    }
    if(!bus.read(EM+offset,size,value,false)) {
        error="ESP32 BLE exchange-memory read failed";return false;
    }
    return true;
}
bool save(XtensaBus &bus,u32 offset,unsigned size,u32 value,std::string &error) {
    if(offset>=EM_SIZE || size>EM_SIZE-offset || (size>1 && (offset&(size-1))) ||
       !bus.write(EM+offset,size,value)) {
        error="ESP32 BLE exchange-memory DMA write failed";return false;
    }
    return true;
}
Result unsupported(std::string &error,const char *message) {error=message;return ERROR;}
Result control(XtensaBus &bus,unsigned index,u32 &cs,u32 &mode,std::string &error) {
    if(index>=16)return unsupported(error,"ESP32 BLE scheduler index exceeds16 entries");
    u32 event=0;
    if(!load(bus,index*4,4,event,error))return ERROR;
    if(!(event&15))return EMPTY;
    /* r_lld_evt_schedule publishes type2 before the16-bit CS pointer. */
    if((event&0xffff)!=2)return unsupported(error,"unsupported ESP32 BLE scheduler entry type/status");
    cs=event>>16;
    if(!cs)return EMPTY;
    if((cs&1) || cs>EM_SIZE-90)
        return unsupported(error,"invalid ESP32 BLE control-structure pointer");
    return load(bus,cs,2,mode,error)?READY:ERROR;
}
void whiten(unsigned channel,Bytes &bytes) {
    unsigned state=channel|64;
    for(size_t i=0;i<bytes.size();++i) {
        u8 value=u8(bytes[i]);
        for(unsigned bit=0;bit<8;++bit) {
            if(state&1){value^=1u<<bit;state^=0x88;}
            state>>=1;
        }
        bytes[i]=(char)value;
    }
}
bool legacy_pdu(const Bytes &pdu) {
    if(pdu.size()<8 || pdu.size()>39 || unsigned(u8(pdu[1]))+2!=pdu.size())return false;
    const u8 header=u8(pdu[0]);const unsigned type=header&15;
    if(type==3)return !(header&0x30) && pdu.size()==14; // SCAN_REQ: ScanA,AdvA
    if(type==5)return !(header&0x10) && pdu.size()==36; // CONNECT_IND: InitA,AdvA,LLData
    if(type==0)return !(header&0x90); // ADV_IND permits ChSel and TxAdd
    if(type==2 || type==4 || type==6)return !(header&0xb0);
    return false; // directed/extended advertising
}
bool advertising_pdu(XtensaBus &bus,const Registers &r,u32 tx,Bytes &pdu,u32 &next,std::string &error) {
    if(!tx || (tx&1) || tx>EM_SIZE-8) {
        error="invalid ESP32 BLE TX descriptor pointer";return false;
    }
    u32 header=0,data=0;
    if(!load(bus,tx,2,next,error) || !load(bus,tx+2,2,header,error) ||
       !load(bus,tx+4,2,data,error))return false;
    const unsigned type=header&255,length=header>>8;
    if((type!=0 && type!=2 && type!=4 && type!=6) || (stored(r,0x3ff71228)&0x10000)) {
        error="unsupported ESP32 BLE advertising PDU/address type";return false;
    }
    if(length<6 || length>37) {error="invalid ESP32 BLE advertising payload length";return false;}
    if(data>=EM_SIZE || length-6>EM_SIZE-data) {
        error="ESP32 BLE advertising payload exceeds exchange memory";return false;
    }
    Bytes candidate;candidate.push_back(char(header));candidate.push_back(char(length));
    const u32 low=stored(r,0x3ff71224),high=stored(r,0x3ff71228);
    for(unsigned i=0;i<6;++i)candidate.push_back(char(i<4?low>>(i*8):high>>((i-4)*8)));
    for(unsigned i=0;i<length-6;++i) {
        u32 byte=0;if(!load(bus,data+i,1,byte,error))return false;
        candidate.push_back(char(byte));
    }
    pdu.swap(candidate);return true;
}
}

Result capture(XtensaBus &bus,const Registers &r,unsigned index,
               Advertising &out,std::string &error) {
    error.clear();
    /* ESP-IDF5.3.6 r_lld_evt_schedule sets the low nibble to2 for BLE and
     * clears bits5:4 before publishing its16-bit control-structure pointer.
     * BR/EDR r_ld_fm_prog_push uses type1 in the same scheduler table. */
    u32 cs=0,mode=0;
    const Result result=control(bus,index,cs,mode,error);
    if(result!=READY)return result;
    u32 aa_lo=0,aa_hi=0,crc_lo=0,crc_hi=0,options=0,channels=0,tx=0;
    if(!load(bus,cs+6,2,aa_lo,error) ||
       !load(bus,cs+8,2,aa_hi,error) || !load(bus,cs+10,2,crc_lo,error) ||
       !load(bus,cs+12,2,crc_hi,error) || !load(bus,cs+14,2,options,error) ||
       !load(bus,cs+18,2,channels,error) ||
       !load(bus,cs+22,2,tx,error))return ERROR;
    /* r_lld_adv_start programs mode4, advertising AA and CRC, channel map.
     * r_lld_pdu_tx_prog publishes the first TX descriptor at CS+22. CS is
     * 90 bytes; advertising uses slot9, 0x00b6+9*90=0x03e0. */
    if((mode&31)!=4)return unsupported(error,"unsupported ESP32 BLE control-structure mode");
    if((aa_lo|(aa_hi<<16))!=0x8e89bed6u || crc_lo!=0x5555 || crc_hi!=0x55)
        return unsupported(error,"unsupported ESP32 BLE advertising access address/CRC initialization");
    /* r_lld_adv_start puts privacy/address-source and address-type fields
     * here. The verified public-address path leaves the whole word clear. */
    if(options)return unsupported(error,"unsupported ESP32 BLE privacy/address-source configuration");
    if(!channels || (channels&~7u))return unsupported(error,"invalid ESP32 BLE advertising channel map");
    if(!tx)return EMPTY;
    Advertising candidate;
    u32 next=0;
    if(!advertising_pdu(bus,r,tx,candidate.pdu,next,error))return ERROR;
    const unsigned type=u8(candidate.pdu[0]);
    /* Actual SDK5.3.6 public ADV_IND uses a two-entry ring:0620->0618,
     * ADV_IND header1200/data0b70, then SCAN_RSP0604/data0b4a->0620.
     * Nonconnectable advertising self-links. Both omit the inserted AdvA. */
    if(type==2) {
        if(next!=tx)return unsupported(error,"unsupported ESP32 BLE advertising descriptor chain");
    } else if(type==0 || type==6) {
        Bytes response;u32 following=0;
        if(next==tx || !advertising_pdu(bus,r,next,response,following,error))
            return unsupported(error,"invalid ESP32 BLE scan-response descriptor");
        if(following!=tx || u8(response[0])!=4)
            return unsupported(error,"unsupported ESP32 BLE scan-response descriptor chain");
    } else return unsupported(error,"unsupported ESP32 BLE first advertising PDU");
    candidate.event_index=index;candidate.control=EM+cs;candidate.descriptor=EM+tx;
    candidate.channel_map=channels;candidate.access_address=aa_lo|(aa_hi<<16);
    candidate.crc_init=crc_lo|((crc_hi&255)<<16);
    out=candidate;return READY;
}

Result capture_scan(XtensaBus &bus,unsigned index,Scan &out,std::string &error) {
    error.clear();u32 cs=0,mode=0;
    const Result result=control(bus,index,cs,mode,error);
    if(result!=READY)return result;
    if((mode&31)!=8 && (mode&31)!=9)return unsupported(error,"unsupported ESP32 BLE scan control-structure mode");
    u32 link=0,aa_lo=0,aa_hi=0,crc_lo=0,crc_hi=0,options=0,channel=0,window=0,maximum=0;
    if(!load(bus,cs+4,2,link,error) || !load(bus,cs+6,2,aa_lo,error) ||
       !load(bus,cs+8,2,aa_hi,error) || !load(bus,cs+10,2,crc_lo,error) ||
       !load(bus,cs+12,2,crc_hi,error) || !load(bus,cs+14,2,options,error) ||
       !load(bus,cs+16,2,channel,error) || !load(bus,cs+20,2,window,error) ||
       !load(bus,cs+26,2,maximum,error))return ERROR;
    /* Actual SDK5.3.6 scan publications: passive format8, active format9,
     * both CS slot10 and options0. Active mode publishes TX descriptor0610
     * at CS+22: self-link0610, header0c03, unused zero address payload.
     * Privacy/whitelist/initiating require other contracts. */
    if(options || (link&0x0fe0))return unsupported(error,"unsupported ESP32 BLE private/filtered scan");
    if((aa_lo|(aa_hi<<16))!=0x8e89bed6u || crc_lo!=0x5555 || crc_hi!=0x55)
        return unsupported(error,"unsupported ESP32 BLE scan access address/CRC initialization");
    if((channel&~0x803fu) || (channel&63)<37 || (channel&63)>39)
        return unsupported(error,"unsupported ESP32 BLE scan channel configuration");
    /* r_lld_evt_schedule writes the event span in625us native clock slots
     * to CS+26, and0x8000|span to CS+20. Zero maximum is the SDK's
     * continuous-window variant; the explicit RX window remains bounded. */
    if(!(window&0x8000) || (window&0x4000) || !(window&0x3fff) || (maximum&0xc000))
        return unsupported(error,"unsupported ESP32 BLE scan window configuration");
    unsigned slots=window&0x3fff;
    if(maximum && maximum<slots)slots=maximum;
    Scan candidate;candidate.event_index=index;candidate.control=EM+cs;
    candidate.active=(mode&31)==9;
    if(candidate.active) {
        u32 tx=0,next=0,header=0;
        if(!load(bus,cs+22,2,tx,error))return ERROR;
        if(!tx || (tx&1) || tx>EM_SIZE-8)
            return unsupported(error,"invalid ESP32 BLE scan-request descriptor pointer");
        if(!load(bus,tx,2,next,error) || !load(bus,tx+2,2,header,error))return ERROR;
        if(next!=tx || header!=0x0c03)
            return unsupported(error,"unsupported ESP32 BLE scan-request descriptor/address type");
        candidate.request_descriptor=EM+tx;
    }
    candidate.link=link&31;candidate.threshold=link>>12;
    candidate.channel=channel&63;candidate.automatic_channel=(channel&0x8000)!=0;
    candidate.window_us=u64(slots)*625;
    out=candidate;return READY;
}

bool encode(const Advertising &a,unsigned channel,Bytes &packet,std::string &error) {
    error.clear();
    if(channel<37 || channel>39 || !(a.channel_map&(1u<<(channel-37))) ||
       a.access_address!=0x8e89bed6u || a.crc_init!=0x555555 ||
       !legacy_pdu(a.pdu)) {
        error="invalid ESP32 BLE legacy advertising packet/channel";return false;
    }
    /* Bluetooth Core6.0 Vol6 PartB3.1/3.2, PartC ADV_NONCONN_IND
     * sample vector: CRC polynomial x24+x10+x9+x6+x4+x3+x+1.
     * PDU bits enter LSB first; CRC register exits bit23 first. */
    u32 crc=a.crc_init;
    for(size_t i=0;i<a.pdu.size();++i)for(unsigned bit=0;bit<8;++bit) {
        const u32 feedback=((crc>>23)^(u8(a.pdu[i])>>bit))&1;
        crc=(crc<<1)&0xffffff;if(feedback)crc^=0x65b;
    }
    Bytes encoded=a.pdu;
    for(unsigned octet=0;octet<3;++octet) {
        u8 value=0;
        for(unsigned bit=0;bit<8;++bit)value|=((crc>>(23-octet*8-bit))&1)<<bit;
        encoded.push_back((char)value);
    }
    whiten(channel,encoded);
    Bytes result;result.push_back(char(0xaa)); // advertising AA starts with bit0=0
    for(unsigned i=0;i<4;++i)result.push_back(char(a.access_address>>(i*8)));
    result+=encoded;packet.swap(result);return true;
}

bool decode(unsigned channel,const Bytes &packet,Bytes &pdu,std::string &error) {
    error.clear();
    static const u8 prefix[]={0xaa,0xd6,0xbe,0x89,0x8e};
    if(channel<37 || channel>39 || packet.size()<16 || packet.size()>47 ||
       packet.compare(0,5,reinterpret_cast<const char *>(prefix),5)!=0) {
        error="invalid BLE advertising preamble/access address/channel/length";return false;
    }
    Bytes body=packet.substr(5);whiten(channel,body);
    Advertising decoded;decoded.channel_map=1u<<(channel-37);
    decoded.access_address=0x8e89bed6;decoded.crc_init=0x555555;
    decoded.pdu=body.substr(0,body.size()-3);
    Bytes expected;
    if(!encode(decoded,channel,expected,error))return false;
    if(expected!=packet) {error="BLE advertising CRC mismatch";return false;}
    pdu.swap(decoded.pdu);return true;
}

void Transmitter::reset() {
    if(air_)air_->controller_reset();
    cancel();transmissions_=events_=receptions_=scans_=0;
}
void Transmitter::cancel() {
    stage_=IDLE;touched_=published_=channel_=0;
    check_at_=deadline_=rx_deadline_=~u64(0);
    scan_action_us_=scan_response_at_=~u64(0);scan_phase_=SCAN_IDLE;rx_response_=false;
    backoff_count_=backoff_limit_=1;scan_successes_=scan_failures_=0;random_=1;
    scan_mode_=false;received_in_window_=0;rx_rssi_=0;
    current_=Advertising();scan_=Scan();frame_=rx_frame_=Frame();
}
void Transmitter::note_write(u32 address,unsigned size,u64 now) {
    const u64 end=u64(address)+size;
    if(!size || address>=EM+64 || end<=EM)return;
    const unsigned first=address<EM?0:(address-EM)/4;
    const unsigned last=end>=EM+64?15:unsigned(end-1-EM)/4;
    for(unsigned i=first;i<=last;++i) {
        touched_|=1u<<i;
        if(end>EM+i*4+2 && address<EM+i*4+4)published_|=1u<<i;
    }
    if(now<check_at_)check_at_=now;
}
bool Transmitter::begin(u64 now,std::string &error) {
    Frame next;next.channel=channel_;
    next.frequency_mhz=channel_==37?2402:channel_==38?2426:2480;
    next.pdu=current_.pdu;
    if(!encode(current_,channel_,next.packet,error))return false;
    const u64 duration=next.packet.size()*8; // LE1M: one microsecond per bit
    if(duration>=~u64(0)-now) {
        error="ESP32 BLE transmission deadline overflow";return false;
    }
    next.started_us=now;next.finished_us=now+duration;
    frame_=next;deadline_=next.finished_us;stage_=ON_AIR;return true;
}
bool Transmitter::begin_scan(XtensaBus &bus,u64 now,std::string &error) {
    if(scan_.window_us>=~u64(0)-now) {
        error="ESP32 BLE scan deadline overflow";return false;
    }
    channel_=scan_.channel;
    if(scan_.automatic_channel) {
        /* scan_channel_setting initializes auto mode with39. Advance the
         * hardware channel once per event:37,38,39. RF retuning is atomic
         * in this functional model; no measured settling time is implied. */
        channel_=channel_==39?37:channel_+1;
        if(!save(bus,scan_.control-EM+16,2,0x8000|channel_,error))return false;
    }
    /* r_lld_evt_end reads these two high-byte RX totals and subtracts the
     * batches already consumed by r_lld_evt_rx. CS+4[15:12] is RXTHR,
     * configured by software, never a hardware receive-count writeback. */
    if(!save(bus,scan_.control-EM+0x54,2,0,error) ||
       !save(bus,scan_.control-EM+0x56,2,0,error))return false;
    received_in_window_=0;deadline_=now+scan_.window_us;stage_=SCAN_WINDOW;
    scan_phase_=SCAN_IDLE;scan_action_us_=scan_response_at_=~u64(0);
    return true;
}
Result Transmitter::receive(unsigned channel,const Bytes &packet,int rssi,u64 now,std::string &error) {
    error.clear();
    const bool advertising=stage_==ADV_LISTEN;
    if((stage_!=SCAN_WINDOW && !advertising) || channel!=channel_ || rx_deadline_!=~u64(0) ||
       now>=deadline_ || rssi < -127 || rssi>20)return EMPTY;
    Bytes pdu;
    if(!decode(channel,packet,pdu,error))return EMPTY;
    const unsigned type=u8(pdu[0])&15;
    const bool response=!advertising && scan_phase_==SCAN_RSP_WAIT;
    if(advertising) {
        if((type!=3 && !(type==5 && u8(current_.pdu[0])==0)) ||
           (now<scan_response_at_ && scan_response_at_-now>2) || now>scan_response_at_+2 ||
           ((u8(pdu[0])>>7)&1)!=((u8(current_.pdu[0])>>6)&1) ||
           pdu.compare(8,6,current_.pdu,2,6)!=0)return EMPTY;
    } else if(response) {
        if(type!=4 || (now<scan_response_at_ && scan_response_at_-now>2) || now>scan_response_at_+2 ||
           ((u8(pdu[0])>>6)&1)!=((u8(frame_.pdu[0])>>7)&1) ||
           pdu.compare(2,6,frame_.pdu,8,6)!=0)return EMPTY;
    } else if(scan_phase_!=SCAN_IDLE || (type!=0 && type!=2 && type!=6))return EMPTY;
    const u64 duration=packet.size()*8;
    if(!advertising && duration>deadline_-now)return EMPTY;
    if(duration>=~u64(0)-now)return EMPTY;
    Frame frame;frame.channel=channel;frame.frequency_mhz=channel==37?2402:channel==38?2426:2480;
    frame.started_us=now;frame.finished_us=now+duration;frame.packet=packet;frame.pdu=pdu;
    rx_frame_=frame;rx_rssi_=rssi;rx_deadline_=frame.finished_us;rx_response_=response;
    if(advertising)deadline_=frame.finished_us+1;
    if(response)scan_action_us_=~u64(0);
    return READY;
}
void Transmitter::finish_scan_attempt(bool success) {
    /* Bluetooth Core Vol6 PartB4.4.3.2 example backoff algorithm. The PRNG
     * is deterministic for repeatable simulation; it is not an RF-noise or
     * ESP32 random-generator timing model. No guessed MMIO status is written. */
    if(success) {
        scan_failures_=0;
        if(++scan_successes_==2) {if(backoff_limit_>1)backoff_limit_/=2;scan_successes_=0;}
    } else {
        scan_successes_=0;
        if(++scan_failures_==2) {if(backoff_limit_<256)backoff_limit_*=2;scan_failures_=0;}
    }
    random_^=random_<<13;random_^=random_>>17;random_^=random_<<5;
    backoff_count_=1+(random_&(backoff_limit_-1));
    scan_phase_=SCAN_IDLE;scan_action_us_=scan_response_at_=~u64(0);
}
bool Transmitter::request_scan(const Registers &r,std::string &error) {
    const unsigned type=u8(rx_frame_.pdu[0])&15;
    if(!scan_.active || (type!=0 && type!=6))return true;
    /* Keep the entire request and longest legal response inside the scan
     * event. Each exchange uses the specified150us inter-frame spacing. */
    if(deadline_-rx_frame_.finished_us<150+176+150+376+2)return true;
    if(--backoff_count_)return true;
    const u32 low=stored(r,0x3ff71224),high=stored(r,0x3ff71228);
    if(high&0x10000) {error="unsupported ESP32 BLE scan-request own-address type";return false;}
    Advertising request;request.channel_map=1u<<(channel_-37);
    request.access_address=0x8e89bed6;request.crc_init=0x555555;
    request.pdu.push_back(char(3|((u8(rx_frame_.pdu[0])&0x40)<<1)));
    request.pdu.push_back(12);
    for(unsigned i=0;i<6;++i)request.pdu.push_back(char(i<4?low>>(i*8):high>>((i-4)*8)));
    request.pdu.append(rx_frame_.pdu,2,6);
    Frame frame;frame.channel=channel_;frame.frequency_mhz=rx_frame_.frequency_mhz;
    frame.pdu=request.pdu;
    if(!encode(request,channel_,frame.packet,error))return false;
    frame.started_us=rx_frame_.finished_us+150;frame.finished_us=frame.started_us+frame.packet.size()*8;
    frame_=frame;scan_phase_=SCAN_REQ_GAP;scan_action_us_=frame.started_us;
    return true;
}
bool Transmitter::finish_receive(XtensaBus &bus,Registers &r,std::string &error) {
    rx_deadline_=~u64(0);
    if(!scan_mode_ && (u8(rx_frame_.pdu[0])&15)==3) {
        /* The advertising descriptor ring supplies the automatic scan
         * response. This functional exchange does not invent software RX
         * status for the hardware-handled SCAN_REQ. */
        u32 descriptor=0,next=0;Bytes response;
        if(!load(bus,current_.descriptor-EM,2,descriptor,error) ||
           !advertising_pdu(bus,r,descriptor,response,next,error))return false;
        if(next!=current_.descriptor-EM || u8(response[0])!=4) {
            error="ESP32 BLE scan-response descriptor changed during reception";return false;
        }
        Advertising packet=current_;packet.pdu=response;
        Frame frame;frame.channel=channel_;frame.frequency_mhz=rx_frame_.frequency_mhz;
        frame.pdu=response;
        if(!encode(packet,channel_,frame.packet,error))return false;
        if(150+frame.packet.size()*8>=~u64(0)-rx_frame_.finished_us) {
            error="ESP32 BLE scan-response deadline overflow";return false;
        }
        frame.started_us=rx_frame_.finished_us+150;frame.finished_us=frame.started_us+frame.packet.size()*8;
        frame_=frame;stage_=ADV_RESPONSE_GAP;deadline_=frame.started_us;
        ++receptions_;if(air_)air_->received(rx_frame_,rx_rssi_);
        return true;
    }
    const u32 rxreg=stored(r,0x3ff7122c),descriptor=rxreg&0x7fff;
    if((descriptor&1) || descriptor<64 || descriptor>0x8000-12) {
        error="invalid ESP32 BLE RX descriptor pointer";return false;
    }
    u32 next=0,data=0;
    if(!load(bus,descriptor,2,next,error) || !load(bus,descriptor+8,2,data,error))return false;
    if(next&0x8000) {
        if(rx_response_)finish_scan_attempt(false);
        return true; // guest still owns this descriptor: no overwrite
    }
    const u32 following=next&0x7fff;
    const unsigned length=unsigned(rx_frame_.pdu.size()-2);
    if((following&1) || following<64 || following>0x8000-12 ||
       data<64 || data>EM_SIZE-length ||
       (data<descriptor+12 && data+length>descriptor) ||
       (data<scan_.control-EM+90 && data+length>scan_.control-EM)) {
        error="invalid ESP32 BLE RX descriptor link/payload pointer";return false;
    }
    /* ROM r_em_buf_init/r_em_buf_rx_free and r_llm_le_adv_report_ind:
     * 12-byte descriptors, ownership15, RX link label[15:11], LL header,
     * signed RSSI/channel, payload pointer, privacy metadata. Write payload
     * and status before handing ownership to software. */
    for(unsigned i=0;i<length;++i)
        if(!save(bus,data+i,1,u8(rx_frame_.pdu[i+2]),error))return false;
    if(!save(bus,descriptor+2,2,scan_.link<<11,error) ||
       !save(bus,descriptor+4,2,u8(rx_frame_.pdu[0])|(u32(length)<<8),error) ||
       !save(bus,descriptor+6,2,(channel_<<8)|u8(rx_rssi_),error) ||
       !save(bus,descriptor+10,2,0,error) ||
       !save(bus,descriptor,2,next|0x8000,error))return false;
    ++received_in_window_;
    if(!save(bus,scan_.control-EM+0x54,2,(received_in_window_&255)<<8,error))return false;
    r[0x3ff7122c]=(rxreg&0xffff8000u)|following;
    if(scan_.threshold && received_in_window_%scan_.threshold==0)
        r[0x3ff71210]=stored(r,0x3ff71210)|2u;
    ++receptions_;if(air_)air_->received(rx_frame_,rx_rssi_);
    if(!scan_mode_) {
        /* A matching CONNECT_IND ends advertising. The native controller
         * receives its normal descriptor/count/event-end interrupt and is
         * responsible for validating parameters and creating the link. */
        r[0x3ff71210]=stored(r,0x3ff71210)|8u;
        ++events_;stage_=IDLE;deadline_=scan_response_at_=~u64(0);
        return true;
    }
    if(rx_response_) {finish_scan_attempt(true);return true;}
    return request_scan(r,error);
}
bool Transmitter::finish_advertising_channel(Registers &r,u64 at,std::string &error) {
    do{++channel_;}while(channel_<=39 && !(current_.channel_map&(1u<<(channel_-37))));
    if(channel_>39) {
        r[0x3ff71210]=stored(r,0x3ff71210)|8u;
        ++events_;stage_=IDLE;deadline_=~u64(0);
    } else {
        if(150>=~u64(0)-at) {error="ESP32 BLE channel-change deadline overflow";return false;}
        deadline_=at+150;stage_=CHANNEL_GAP;
    }
    return true;
}
bool Transmitter::advance(XtensaBus &bus,Registers &r,u64 now,u64 clock,std::string &error) {
    error.clear();
    if(check_at_<=now) {
        const unsigned touched=touched_,published=published_;
        touched_=published_=0;check_at_=~u64(0);
        for(unsigned i=0;i<16;++i)if(touched&(1u<<i)) {
            u32 entry=0;if(!load(bus,i*4,4,entry,error))return false;
            if(!(entry&15) || !(entry>>16)) {
                if(stage_!=IDLE && current_.event_index==i) {
                    stage_=IDLE;deadline_=rx_deadline_=scan_action_us_=~u64(0);scan_phase_=SCAN_IDLE;
                    if(!backoff_count_)backoff_count_=1;
                }
                continue;
            }
            if(!(published&(1u<<i)))continue;
            u32 cs=0,mode=0;Result result=control(bus,i,cs,mode,error);
            if(result!=READY){if(result==ERROR)return false;continue;}
            Advertising next;Scan next_scan;
            const bool scan_mode=(mode&31)==8 || (mode&31)==9;
            result=scan_mode?capture_scan(bus,i,next_scan,error):capture(bus,r,i,next,error);
            if(result==ERROR)return false;
            if(result==EMPTY)continue;
            if(stage_!=IDLE) {
                error="overlapping ESP32 BLE radio events are unsupported";return false;
            }
            /* Scheduler table indices are native625us slots modulo16.
             * A late publication waits for the next occurrence of its slot.
             * The caller supplies the modeled RWBLE timing-generator clock. */
            const unsigned slot=unsigned(clock/625)&15,phase=unsigned(clock%625);
            unsigned slots=(i+16-slot)&15;
            if(!slots && phase)slots=16;
            const u64 wait=u64(slots)*625-phase;
            if(wait>=~u64(0)-now) {
                error="ESP32 BLE event deadline overflow";return false;
            }
            current_=next;current_.event_index=i;scan_=next_scan;scan_mode_=scan_mode;
            deadline_=now+wait;stage_=WAIT_START;
            if(!scan_mode_)for(channel_=37;!(current_.channel_map&(1u<<(channel_-37)));++channel_){}
        }
    }
    while(stage_!=IDLE && (deadline_<=now || rx_deadline_<=now || scan_action_us_<=now)) {
        if(rx_deadline_<=deadline_ && rx_deadline_<=scan_action_us_ && rx_deadline_<=now) {
            if(!finish_receive(bus,r,error))return false;
            continue;
        }
        if(scan_action_us_<deadline_ && scan_action_us_<=now) {
            if(scan_phase_==SCAN_REQ_GAP) {
                scan_phase_=SCAN_REQ_ON_AIR;scan_action_us_=frame_.finished_us;
            } else if(scan_phase_==SCAN_REQ_ON_AIR) {
                ++transmissions_;scan_phase_=SCAN_RSP_WAIT;
                scan_response_at_=frame_.finished_us+150;scan_action_us_=scan_response_at_+3;
                if(air_)air_->transmit(frame_);
            } else finish_scan_attempt(false);
            continue;
        }
        const u64 at=deadline_;
        if(stage_==WAIT_START && scan_mode_) {
            if(!begin_scan(bus,at,error))return false;
        } else if(stage_==SCAN_WINDOW) {
            r[0x3ff71210]=stored(r,0x3ff71210)|8u;
            ++scans_;stage_=IDLE;deadline_=rx_deadline_=scan_action_us_=~u64(0);scan_phase_=SCAN_IDLE;
        } else if(stage_==WAIT_START || stage_==CHANNEL_GAP) {
            if(stage_==WAIT_START && u8(current_.pdu[0])!=2) {
                u32 link=0;
                if(!load(bus,current_.control-EM+4,2,link,error))return false;
                if((link&0xfff)!=9) {error="unsupported ESP32 BLE advertising RX link label";return false;}
                if(!save(bus,current_.control-EM+0x54,2,0,error) ||
                   !save(bus,current_.control-EM+0x56,2,0,error))return false;
                scan_.control=current_.control;scan_.link=link&31;scan_.threshold=link>>12;
                received_in_window_=0;
            }
            if(!begin(at,error))return false;
        } else if(stage_==ADV_RESPONSE_GAP) {
            stage_=ADV_RESPONSE_ON_AIR;deadline_=frame_.finished_us;
        } else if(stage_==ADV_LISTEN) {
            if(!finish_advertising_channel(r,at,error))return false;
        } else {
            ++transmissions_;
            if(air_)air_->transmit(frame_);
            if(stage_==ON_AIR && u8(current_.pdu[0])!=2) {
                /* Start requests150us after ADV_IND/ADV_SCAN_IND. A2us
                 * tolerance bounds this functional receiver's start window;
                 * no analog acquisition/settling measurement is implied. */
                if(153>=~u64(0)-at) {error="ESP32 BLE advertising receive deadline overflow";return false;}
                scan_response_at_=at+150;deadline_=scan_response_at_+3;stage_=ADV_LISTEN;
            } else {
                if(!finish_advertising_channel(r,at,error))return false;
            }
        }
    }
    return true;
}
}
