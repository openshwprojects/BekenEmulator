#include "wpa2_supplicant.h"
#include "crypto_prims.h"

namespace wpa2 {
namespace {
const u16 M1 = 0x008a, M2 = 0x010a, M3 = 0x13ca, M4 = 0x030a;
const u16 GROUP1 = 0x1382, GROUP2 = 0x0302;

bool zero(const Bytes &data)
{
    for (size_t i = 0; i < data.size(); ++i)
        if (data[i]) return false;
    return true;
}

bool contains_suite(const Bytes &ie,size_t &offset,const Bytes &selected)
{
    if(offset+2>ie.size())return false;
    const unsigned count=g16le(ie,offset);offset+=2;
    if(!count || count>(ie.size()-offset)/4)return false;
    bool found=false;
    for(unsigned i=0;i<count;++i,offset+=4)if(ie.compare(offset,4,selected)==0)found=true;
    return found;
}

struct KeyData {
    Bytes rsn, gtk;
    int index;
    KeyData() : index(-1) {}
};

bool parse_data(const Bytes &data, KeyData &out)
{
    KeyData parsed;
    size_t offset = 0;
    while (offset < data.size()) {
        const u8 id = (u8)data[offset];
        /* IEEE802.11 AES-wrap padding is dd followed by zero octets. */
        if (id == 0xdd && (offset + 1 == data.size() || data[offset + 1] == 0)) {
            if (!zero(data.substr(offset + 1))) return false;
            offset = data.size();
            break;
        }
        if (offset + 2 > data.size()) return false;
        const size_t len = (u8)data[offset + 1];
        if (len > data.size() - offset - 2) return false;
        const Bytes body = data.substr(offset + 2, len);
        if (id == 48) {
            if (!parsed.rsn.empty()) return false;
            parsed.rsn = data.substr(offset, len + 2);
        } else if (id == 0xdd && len >= 4 && body.substr(0, 3) == H("000fac")) {
            const u8 type = (u8)body[3];
            if (type == 1) {
                if (!parsed.gtk.empty() || (len != 22 && len != 38) ||
                    ((u8)body[4] & 0xf8) || body[5]) return false;
                parsed.index = (u8)body[4] & 3;
                parsed.gtk = body.substr(6);
            } else {
                /* Do not silently establish an association requiring IGTK,
                 * BIGTK, extended key IDs, or another unsupported key type. */
                return false;
            }
        }
        offset += len + 2;
    }
    out = parsed;
    return true;
}
}

bool supports_rsn_ie(const Bytes &ie)
{
    return !station_rsn_ie(ie).empty();
}

Bytes station_rsn_ie(const Bytes &ie)
{
    if(ie.size()<20 || u8(ie[0])!=48 || u8(ie[1])!=ie.size()-2 || g16le(ie,2)!=1 ||
       ie.compare(4,3,H("000fac"))!=0 || (ie[7]!=2 && ie[7]!=4))return Bytes();
    size_t offset=8;
    if(!contains_suite(ie,offset,H("000fac04")) || !contains_suite(ie,offset,H("000fac02")))return Bytes();
    unsigned capabilities=0;
    if(offset<ie.size()) {
        if(offset+2>ie.size())return Bytes();
        capabilities=g16le(ie,offset);offset+=2;
        // Mandatory PMF, extended key IDs and OCV require additional contracts.
        if(capabilities&0x6040)return Bytes();
    }
    if(offset<ie.size()) {
        if(offset+2>ie.size())return Bytes();
        const unsigned count=g16le(ie,offset);offset+=2;
        if(count>(ie.size()-offset)/16)return Bytes();
        offset+=16*count; // no PMKSA caching; perform the complete PSK handshake.
    }
    if(offset<ie.size()) {
        // ESP-IDF advertises optional PMF and BIP-CMAC128. Declining optional
        // PMF leaves ordinary data protected by the selected CCMP/TKIP keys.
        if(!(capabilities&0x80) || ie.size()-offset!=4 || ie.compare(offset,4,H("000fac06"))!=0)return Bytes();
        offset+=4;
    }
    if(offset!=ie.size())return Bytes();
    Bytes selected=RSN_IE();selected[7]=ie[7];return selected;
}

Supplicant::Supplicant(const std::string &passphrase, const std::string &ssid,
                       const Bytes &ap_mac, const Bytes &sta_mac,
                       const Bytes *snonce, const Bytes *ap_rsn_ie)
    : valid_(false), established_(false), pending_(false), replay_set_(false),
      aa_(ap_mac), spa_(sta_mac), ap_rsn_(ap_rsn_ie ? *ap_rsn_ie : RSN_IE()),
      station_rsn_(station_rsn_ie(ap_rsn_)), fixed_snonce_(snonce ? *snonce : Bytes()), replay_(0), m1_replay_(0),
      key_generation_(0), gtk_generation_(0), gtk_index_(-1)
{
    if (aa_.size() != 6 || spa_.size() != 6 || aa_ == spa_ ||
        ((u8)aa_[0] & 1) || ((u8)spa_[0] & 1) || zero(aa_) || zero(spa_) ||
        (snonce && (snonce->size() != 32 || zero(*snonce))) || station_rsn_.empty()) {
        error_ = "Unsupported WPA2-PSK/CCMP association parameters";
        return;
    }
    master_ = credential_key(passphrase, ssid);
    if (master_.empty()) {
        error_ = "Invalid WPA2 passphrase, PSK or SSID";
        return;
    }
    valid_ = true;
}

Bytes Supplicant::reject(const char *message)
{
    error_ = message;
    return Bytes();
}

void Supplicant::install_gtk(const Bytes &gtk, int index, const Bytes &rsc)
{
    if (gtk_ != gtk) {
        gtk_ = gtk;
        gtk_rsc_ = rsc;
        ++gtk_generation_;
    }
    /* A repeated key must not reset its receive packet number, even when an
     * authenticator sends it under a different replay counter or key index. */
    gtk_index_ = index;
}

Bytes Supplicant::on_message(const Bytes &data, bool &has_reply)
{
    has_reply = false;
    if (!valid_) return Bytes();
    const EapolKey message = parse_eapol_key(data);
    if (!message.valid) return reject("Malformed EAPOL-Key frame");

    /* Compare the complete authenticated frame, not just replay/ANonce. This
     * duplicate path cannot install keys or reset CCMP packet numbers. */
    if (!last_frame_.empty() && message.frame == last_frame_) {
        error_.clear();
        has_reply = true;
        return last_reply_;
    }

    if (message.key_info == M1) {
        if (message.key_len != 16 || zero(message.nonce) || !zero(message.mic) ||
            !zero(message.rsc)) return reject("Invalid WPA2 message1 fields");
        if (replay_set_ && message.replay <= replay_)
            return reject("Stale WPA2 message1 replay counter");
        if (pending_ && message.replay < m1_replay_)
            return reject("Stale pending WPA2 message1 replay counter");
        if (pending_ && message.replay == m1_replay_ && message.nonce != anonce_)
            return reject("Changed WPA2 message1 nonce at the same replay counter");
        /* M1 may carry a PMKID KDE. It is advisory for full PSK derivation;
         * validate its framing even though this peer has no PMKSA cache. */
        size_t p = 0;
        while (p < message.key_data.size()) {
            if (p + 2 > message.key_data.size() ||
                (u8)message.key_data[p + 1] > message.key_data.size() - p - 2)
                return reject("Malformed WPA2 message1 key data");
            p += 2 + (u8)message.key_data[p + 1];
        }
        Bytes next_snonce = pending_ ? snonce_ :
            (fixed_snonce_.empty() ? os_urandom(32) : fixed_snonce_);
        if (next_snonce.size() != 32 || zero(next_snonce))
            return reject("Cannot obtain a WPA2 station nonce");
        Bytes next_kck, next_kek, next_tk;
        ptk(master_, aa_, spa_, message.nonce, next_snonce, next_kck, next_kek, next_tk);
        Bytes reply = build_eapol_key(M2, message.replay, next_snonce, station_rsn_, &next_kck, 0);
        anonce_ = message.nonce;
        snonce_ = next_snonce;
        pending_kck_ = next_kck;
        pending_kek_ = next_kek;
        pending_tk_ = next_tk;
        m1_replay_ = message.replay;
        pending_ = true;
        error_.clear();
        has_reply = true;
        return reply;
    }

    const bool pairwise = message.key_info == M3;
    if (!pairwise && message.key_info != GROUP1)
        return reject("Unsupported WPA2 EAPOL-Key flags or descriptor version");
    if ((!pending_ && !established_) || (!pairwise && !established_))
        return reject("WPA2 key message before pairwise negotiation");
    if (replay_set_ && message.replay <= replay_)
        return reject("Stale WPA2 authenticated replay counter");
    if (pairwise && (message.key_len != 16 || message.nonce != anonce_ ||
        (pending_ && message.replay <= m1_replay_)))
        return reject("WPA2 message3 nonce, key length or replay mismatch");
    /* RSN group messages use zero in hostapd/ESP-IDF wpa_auth.c; some APs
     * retain the CCMP key size. The authenticated KDE defines the real size. */
    if (!pairwise && message.key_len != 0 && message.key_len != (group_tkip()?32:16))
        return reject("Invalid WPA2 group key length");

    const Bytes &mic_key = pairwise && pending_ ? pending_kck_ : kck_;
    const Bytes &wrap_key = pairwise && pending_ ? pending_kek_ : kek_;
    if (!ct_equal(key_mic(mic_key, message.frame), message.mic))
        return reject("WPA2 EAPOL-Key MIC mismatch");
    bool unwrapped = false;
    const Bytes plain = aes_key_unwrap(wrap_key, message.key_data, unwrapped);
    KeyData keys;
    if (!unwrapped || !parse_data(plain, keys))
        return reject("Malformed or unauthenticated WPA2 wrapped key data");
    if (keys.gtk.size() != (group_tkip()?32u:16u) || keys.index < 0)
        return reject("Missing or mismatched WPA2 group key");
    if (pairwise && keys.rsn != ap_rsn_)
        return reject("WPA2 message3 RSN differs from the selected access point");
    if (!pairwise && !keys.rsn.empty())
        return reject("Unexpected RSN element in WPA2 group rekey");

    /* All parsing/authentication succeeds before any key or replay state is
     * committed. Matches the order in ESP-IDF rsn_supp/wpa.c, including its
     * protection against reinstalling an already installed PTK/GTK. */
    Bytes reply = build_eapol_key(pairwise ? M4 : GROUP2, message.replay,
                                  Bytes(), Bytes(), &mic_key, 0);
    if (pairwise && pending_) {
        if (tk_ != pending_tk_) ++key_generation_;
        kck_ = pending_kck_;
        kek_ = pending_kek_;
        tk_ = pending_tk_;
        pending_ = false;
        established_ = true;
    }
    install_gtk(keys.gtk, keys.index, message.rsc);
    replay_ = message.replay;
    replay_set_ = true;
    last_frame_ = message.frame;
    last_reply_ = reply;
    error_.clear();
    has_reply = true;
    return reply;
}

} /* namespace wpa2 */
