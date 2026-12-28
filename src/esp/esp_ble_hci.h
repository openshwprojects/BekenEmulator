#ifndef BK_ESP_BLE_HCI_H
#define BK_ESP_BLE_HCI_H

#include "common.h"
#include <deque>

/* A Bluetooth LE controller at the HCI boundary (Core spec Vol 4 Part E),
 * for firmware whose host stack talks to the ESP-IDF controller through the
 * VHCI API (esp_vhci_host_send_packet / notify_host_recv). The radio and link
 * layer are replaced by a direct link to one external central: it sees what
 * the device advertises, connects, and exchanges L2CAP frames, which arrive
 * at the host as ACL data exactly as from a real controller.
 *
 * Packets use the H4 framing the VHCI API carries: 0x01 command, 0x02 ACL,
 * 0x04 event. Peer notifications are newline-free JSON objects. */
class EspBleHci {
public:
    EspBleHci();
    void reset();
    /* The chip reset: the link drops and advertising stops for the peer. */
    void chip_reset();
    void set_address(const Bytes &address); /* 6 bytes, most significant first */

    /* Host side (the guest). */
    void host_packet(const Bytes &h4);
    bool host_pending() const { return !to_host_.empty(); }
    Bytes pop_to_host();

    /* Peer side (the external central). */
    bool connect(const Bytes &peer, std::string &error);
    bool disconnect(u8 reason, std::string &error);
    bool send_l2cap(u16 cid, const Bytes &payload, std::string &error);
    bool advertising() const { return adv_enabled_; }
    bool connected() const { return connected_; }
    std::deque<std::string> peer_events; /* JSON lines for the central */
    std::deque<std::string> log;         /* console notes */

    u64 commands() const { return commands_; }
    std::string advert_json() const; /* current advertising state as a peer event */

private:
    std::deque<Bytes> to_host_;
    Bytes address_, adv_data_, scan_response_, peer_;
    Bytes le_event_mask_;
    u8 adv_type_;
    bool adv_enabled_, connected_;
    u16 handle_, interval_, latency_, timeout_;
    Bytes rx_l2cap_; /* host-to-peer L2CAP PDU being reassembled */
    u64 commands_;
    u32 random_;

    void command(u16 opcode, const Bytes &params);
    void complete(u16 opcode, const Bytes &ret);
    void status(u16 opcode, u8 code);
    void event(u8 code, const Bytes &params);
    void le_meta(u8 subevent, const Bytes &params);
    void acl_from_host(const Bytes &packet);
    void set_advertising(bool enabled);
    void disconnected(u8 reason);
    void note(const std::string &text);
};

#endif
