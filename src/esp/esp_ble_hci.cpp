#include "esp/esp_ble_hci.h"

namespace {
const u8 H4_CMD = 0x01, H4_ACL = 0x02, H4_EVT = 0x04;
const u8 EVT_DISCONNECTION = 0x05, EVT_REMOTE_VERSION = 0x0c, EVT_COMMAND_COMPLETE = 0x0e,
         EVT_COMMAND_STATUS = 0x0f, EVT_COMPLETED_PACKETS = 0x13, EVT_LE_META = 0x3e;
const u8 LE_CONN_COMPLETE = 0x01, LE_CONN_UPDATE = 0x03, LE_REMOTE_FEATURES = 0x04,
         LE_DATA_LENGTH = 0x07, LE_ENH_CONN_COMPLETE = 0x0a, LE_PHY_UPDATE = 0x0c;
const unsigned ACL_MTU = 251; /* LE ACL data length both ways */
const unsigned ACL_BUFFERS = 12;

Bytes le16(unsigned v) { Bytes b(2, '\0'); b[0] = (char)(v & 0xff); b[1] = (char)((v >> 8) & 0xff); return b; }
unsigned get16(const Bytes &b, size_t at) { return at + 1 < b.size() ? (u8)b[at] | ((u8)b[at + 1] << 8) : 0; }
Bytes b1(unsigned v) { return Bytes(1, (char)(v & 0xff)); }
std::string hex(const Bytes &b) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < b.size(); ++i) { out += digits[(u8)b[i] >> 4]; out += digits[(u8)b[i] & 15]; }
    return out;
}
std::string address_text(const Bytes &a) {
    std::string out;
    for (size_t i = 0; i < a.size(); ++i) out += strf(i ? ":%02X" : "%02X", (u8)a[i]);
    return out;
}
/* HCI carries addresses least significant byte first. */
Bytes reversed(const Bytes &a) { return Bytes(a.rbegin(), a.rend()); }
}

EspBleHci::EspBleHci() : address_("\x02\x00\x00\x00\xb1\xe5", 6), adv_enabled_(false), connected_(false),
    random_(0x2545f491u) { reset(); }

void EspBleHci::reset()
{
    to_host_.clear();
    adv_data_.clear();
    scan_response_.clear();
    peer_.clear();
    le_event_mask_.assign(8, '\0');
    le_event_mask_[0] = 0x1f; /* the specification's default LE event mask */
    adv_type_ = 0;
    adv_enabled_ = connected_ = false;
    handle_ = 0x0001;
    interval_ = 24; latency_ = 0; timeout_ = 400;
    rx_l2cap_.clear();
    commands_ = 0;
}

void EspBleHci::chip_reset()
{
    if (connected_) peer_events.push_back("{\"ev\":\"disconnected\",\"reason\":8}");
    if (adv_enabled_) { adv_enabled_ = false; peer_events.push_back(advert_json()); }
    connected_ = false;
    note("controller reset by a chip reset");
    reset();
}

void EspBleHci::set_address(const Bytes &address) { if (address.size() == 6) address_ = address; }

void EspBleHci::note(const std::string &text) { log.push_back("[BLE] " + text); }

Bytes EspBleHci::pop_to_host()
{
    if (to_host_.empty()) return Bytes();
    Bytes front = to_host_.front();
    to_host_.pop_front();
    return front;
}

void EspBleHci::event(u8 code, const Bytes &params)
{
    Bytes packet = b1(H4_EVT) + b1(code) + b1((unsigned)params.size()) + params;
    to_host_.push_back(packet);
}

void EspBleHci::complete(u16 opcode, const Bytes &ret)
{
    event(EVT_COMMAND_COMPLETE, b1(1) + le16(opcode) + ret);
}

void EspBleHci::status(u16 opcode, u8 code)
{
    event(EVT_COMMAND_STATUS, b1(code) + b1(1) + le16(opcode));
}

void EspBleHci::le_meta(u8 subevent, const Bytes &params) { event(EVT_LE_META, b1(subevent) + params); }

std::string EspBleHci::advert_json() const
{
    /* ADV_IND / ADV_DIRECT_IND accept connections; SCAN_IND / NONCONN_IND do not. */
    const bool connectable = adv_type_ == 0 || adv_type_ == 1 || adv_type_ == 4;
    return strf("{\"ev\":\"adv\",\"enabled\":%s,\"connectable\":%s,\"address\":\"%s\",\"data\":\"%s\",\"scan_response\":\"%s\"}",
        adv_enabled_ ? "true" : "false", connectable ? "true" : "false", address_text(address_).c_str(),
        hex(adv_data_).c_str(), hex(scan_response_).c_str());
}

void EspBleHci::set_advertising(bool enabled)
{
    if (adv_enabled_ == enabled) return;
    adv_enabled_ = enabled;
    note(enabled ? "advertising" : "advertising stopped");
    peer_events.push_back(advert_json());
}

void EspBleHci::host_packet(const Bytes &h4)
{
    if (h4.empty()) return;
    if ((u8)h4[0] == H4_CMD && h4.size() >= 4) {
        const unsigned length = (u8)h4[3];
        if (h4.size() < 4 + length) { note("short HCI command dropped"); return; }
        ++commands_;
        command((u16)get16(h4, 1), h4.substr(4, length));
    } else if ((u8)h4[0] == H4_ACL && h4.size() >= 5) {
        acl_from_host(h4.substr(1));
    } else {
        note(strf("unsupported H4 packet type 0x%02x dropped", (u8)h4[0]));
    }
}

void EspBleHci::command(u16 opcode, const Bytes &p)
{
    Bytes zero8(8, '\0');
    switch (opcode) {
    /* Controller and baseband */
    case 0x0c03: /* Reset */
        if (connected_) disconnected(0x16);
        adv_enabled_ = false;
        complete(opcode, b1(0));
        break;
    case 0x0c01: case 0x0c63: case 0x0c31: case 0x0c33: case 0x0c35: case 0x0c6d:
        complete(opcode, b1(0)); /* event masks, host flow control, LE host support */
        break;
    /* Informational */
    case 0x1001: /* Read Local Version Information: 5.0, Espressif */
        complete(opcode, b1(0) + b1(0x09) + le16(0x0000) + b1(0x09) + le16(0x02e5) + le16(0x0000));
        break;
    case 0x1002: complete(opcode, b1(0) + Bytes(64, '\xff')); break; /* Supported Commands */
    case 0x1003: { /* Supported Features: LE supported, BR/EDR not supported */
        Bytes f(8, '\0'); f[4] = 0x60;
        complete(opcode, b1(0) + f);
        break;
    }
    case 0x1005: complete(opcode, b1(0) + le16(0) + b1(0) + le16(0) + le16(0)); break;
    case 0x1009: complete(opcode, b1(0) + reversed(address_)); break; /* BD_ADDR */
    case 0x1405: complete(opcode, b1(0) + le16(handle_) + b1((u8)-50)); break; /* Read RSSI */
    /* Link control */
    case 0x0406: { /* Disconnect */
        if (!connected_ || get16(p, 0) != handle_) { status(opcode, 0x02); break; }
        status(opcode, 0);
        note("host disconnects");
        disconnected(0x16);
        break;
    }
    case 0x041d: /* Read Remote Version Information */
        if (!connected_) { status(opcode, 0x02); break; }
        status(opcode, 0);
        event(EVT_REMOTE_VERSION, b1(0) + le16(handle_) + b1(0x09) + le16(0xffff) + le16(0));
        break;
    /* LE controller */
    case 0x2001: /* LE Set Event Mask */
        if (p.size() >= 8) le_event_mask_ = p.substr(0, 8);
        complete(opcode, b1(0));
        break;
    case 0x2002: complete(opcode, b1(0) + le16(ACL_MTU) + b1(ACL_BUFFERS)); break; /* LE Read Buffer Size */
    case 0x2060: complete(opcode, b1(0) + le16(ACL_MTU) + b1(ACL_BUFFERS) + le16(0) + b1(0)); break;
    case 0x2003: { /* LE Local Supported Features: data length extension */
        Bytes f(8, '\0'); f[0] = 0x20;
        complete(opcode, b1(0) + f);
        break;
    }
    case 0x2005: case 0x200b: case 0x200c: case 0x2010: case 0x2011: case 0x2012:
    case 0x2024: case 0x2027: case 0x2028: case 0x2029: case 0x202d: case 0x202e:
    case 0x2031: case 0x204e: case 0x2035: case 0x203c: case 0x203d:
        complete(opcode, b1(0)); /* addresses, scanning, lists, privacy, default PHY */
        break;
    case 0x2006: /* LE Set Advertising Parameters */
        if (p.size() >= 5) {
            interval_ = (u16)get16(p, 0);
            adv_type_ = (u8)p[4];
        }
        complete(opcode, b1(0));
        break;
    case 0x2007: complete(opcode, b1(0) + b1(0)); break; /* Adv Channel TX Power */
    case 0x2008: /* LE Set Advertising Data */
        adv_data_ = p.empty() ? Bytes() : p.substr(1, std::min<size_t>((u8)p[0], p.size() - 1));
        complete(opcode, b1(0));
        if (adv_enabled_) peer_events.push_back(advert_json());
        break;
    case 0x2009: /* LE Set Scan Response Data */
        scan_response_ = p.empty() ? Bytes() : p.substr(1, std::min<size_t>((u8)p[0], p.size() - 1));
        complete(opcode, b1(0));
        if (adv_enabled_) peer_events.push_back(advert_json());
        break;
    case 0x200a: /* LE Set Advertising Enable */
        if (!p.empty() && p[0] && connected_) { complete(opcode, b1(0x0c)); break; } /* one link */
        complete(opcode, b1(0));
        set_advertising(!p.empty() && p[0] != 0);
        break;
    case 0x200f: complete(opcode, b1(0) + b1(12)); break; /* Filter Accept List Size */
    case 0x2013: /* LE Connection Update */
        if (!connected_ || p.size() < 10) { status(opcode, 0x02); break; }
        status(opcode, 0);
        interval_ = (u16)get16(p, 4); latency_ = (u16)get16(p, 6); timeout_ = (u16)get16(p, 8);
        le_meta(LE_CONN_UPDATE, b1(0) + le16(handle_) + le16(interval_) + le16(latency_) + le16(timeout_));
        break;
    case 0x2016: /* LE Read Remote Features */
        if (!connected_) { status(opcode, 0x02); break; }
        status(opcode, 0);
        le_meta(LE_REMOTE_FEATURES, b1(0) + le16(handle_) + zero8);
        break;
    case 0x2018: { /* LE Rand */
        Bytes r(8, '\0');
        for (unsigned i = 0; i < 8; ++i) {
            random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
            r[i] = (char)(random_ & 0xff);
        }
        complete(opcode, b1(0) + r);
        break;
    }
    case 0x201c: complete(opcode, b1(0) + Bytes(8, '\xff')); break; /* Supported States */
    case 0x2022: /* LE Set Data Length */
        complete(opcode, b1(0) + le16(get16(p, 0)));
        if (connected_)
            le_meta(LE_DATA_LENGTH, le16(handle_) + le16(ACL_MTU) + le16(2120) + le16(ACL_MTU) + le16(2120));
        break;
    case 0x2023: complete(opcode, b1(0) + le16(27) + le16(328)); break; /* Suggested Default Data Length */
    case 0x202a: complete(opcode, b1(0) + b1(8)); break;                 /* Resolving List Size */
    case 0x202f: complete(opcode, b1(0) + le16(ACL_MTU) + le16(2120) + le16(ACL_MTU) + le16(2120)); break;
    case 0x2030: complete(opcode, b1(0) + le16(handle_) + b1(1) + b1(1)); break; /* Read PHY: 1M */
    case 0x2032: /* LE Set PHY */
        if (!connected_) { status(opcode, 0x02); break; }
        status(opcode, 0);
        le_meta(LE_PHY_UPDATE, b1(0) + le16(handle_) + b1(1) + b1(1));
        break;
    case 0x2036: complete(opcode, b1(0) + b1(0)); break;      /* Ext Adv Parameters: tx power */
    case 0x203a: complete(opcode, b1(0) + le16(31)); break;   /* Max Adv Data Length */
    case 0x203b: complete(opcode, b1(0) + b1(1)); break;      /* Number of Adv Sets */
    case 0x204b: complete(opcode, b1(0) + b1(0) + b1(0)); break; /* Transmit Power */
    default:
        if ((opcode >> 10) == 0x3f) { complete(opcode, b1(0)); break; } /* vendor specific */
        note(strf("unknown HCI command 0x%04x (OGF 0x%02x OCF 0x%03x)", opcode, opcode >> 10, opcode & 0x3ff));
        complete(opcode, b1(0x01));
        break;
    }
}

void EspBleHci::acl_from_host(const Bytes &packet)
{
    const unsigned header = get16(packet, 0), length = get16(packet, 2);
    const unsigned handle = header & 0x0fff, boundary = (header >> 12) & 3;
    /* The buffer is consumed whatever the link state: report it free. */
    event(EVT_COMPLETED_PACKETS, b1(1) + le16(handle) + le16(1));
    if (!connected_ || handle != handle_ || packet.size() < 4 + length) return;
    const Bytes data = packet.substr(4, length);
    if (boundary == 1) rx_l2cap_ += data; /* continuation */
    else rx_l2cap_ = data;                /* first fragment */
    if (rx_l2cap_.size() < 4) return;
    const unsigned pdu = get16(rx_l2cap_, 0);
    if (rx_l2cap_.size() < 4 + pdu) return;
    const unsigned cid = get16(rx_l2cap_, 2);
    peer_events.push_back(strf("{\"ev\":\"l2cap\",\"cid\":%u,\"data\":\"%s\"}", cid, hex(rx_l2cap_.substr(4, pdu)).c_str()));
    rx_l2cap_.clear();
}

bool EspBleHci::connect(const Bytes &peer, std::string &error)
{
    if (connected_) { error = "already connected"; return false; }
    if (!adv_enabled_) { error = "the device is not advertising"; return false; }
    if (!(adv_type_ == 0 || adv_type_ == 1 || adv_type_ == 4)) { error = "the advertising is not connectable"; return false; }
    peer_ = peer.size() == 6 ? peer : Bytes("\x02\x00\x00\x00\xce\x01", 6);
    adv_enabled_ = false;
    connected_ = true;
    rx_l2cap_.clear();
    interval_ = 24; latency_ = 0; timeout_ = 400;
    const bool enhanced = (u8)le_event_mask_[1] & 0x02; /* bit 9 */
    Bytes params = b1(0) + le16(handle_) + b1(1) /* peripheral */ + b1(0) + reversed(peer_);
    if (enhanced) params += Bytes(12, '\0');
    params += le16(interval_) + le16(latency_) + le16(timeout_) + b1(0);
    le_meta(enhanced ? LE_ENH_CONN_COMPLETE : LE_CONN_COMPLETE, params);
    note("central " + address_text(peer_) + " connected");
    peer_events.push_back(strf("{\"ev\":\"connected\",\"handle\":%u}", handle_));
    return true;
}

void EspBleHci::disconnected(u8 reason)
{
    if (!connected_) return;
    connected_ = false;
    rx_l2cap_.clear();
    event(EVT_DISCONNECTION, b1(0) + le16(handle_) + b1(reason));
    peer_events.push_back(strf("{\"ev\":\"disconnected\",\"reason\":%u}", reason));
}

bool EspBleHci::disconnect(u8 reason, std::string &error)
{
    if (!connected_) { error = "not connected"; return false; }
    note(strf("central disconnects (reason 0x%02x)", reason));
    disconnected(reason);
    return true;
}

bool EspBleHci::send_l2cap(u16 cid, const Bytes &payload, std::string &error)
{
    if (!connected_) { error = "not connected"; return false; }
    if (payload.size() > 0xffff - 4) { error = "L2CAP PDU too long"; return false; }
    const Bytes pdu = le16((unsigned)payload.size()) + le16(cid) + payload;
    for (size_t at = 0; at < pdu.size(); at += ACL_MTU) {
        const Bytes part = pdu.substr(at, ACL_MTU);
        const unsigned header = handle_ | ((at ? 1u : 2u) << 12); /* continuation / first */
        to_host_.push_back(b1(H4_ACL) + le16(header) + le16((unsigned)part.size()) + part);
    }
    return true;
}
