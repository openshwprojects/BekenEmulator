/* WPA2-PSK station handshake: CCMP pairwise, CCMP or TKIP group traffic. */
#ifndef BK_WPA2_SUPPLICANT_H
#define BK_WPA2_SUPPLICANT_H

#include "wpa2.h"

namespace wpa2 {

bool supports_rsn_ie(const Bytes &ie);
/* Select CCMP/PSK while preserving the advertised group cipher. An empty
 * result rejects unsupported/malformed offers. Optional PMF is not selected. */
Bytes station_rsn_ie(const Bytes &advertised);

class Supplicant {
public:
    /* ap_rsn_ie is the complete RSN IE advertised by the selected AP. A fixed
     * snonce is only for reproducible tests; normal associations use OS entropy. */
    Supplicant(const std::string &passphrase, const std::string &ssid,
               const Bytes &ap_mac, const Bytes &sta_mac,
               const Bytes *snonce = 0, const Bytes *ap_rsn_ie = 0);
    Bytes on_message(const Bytes &data, bool &has_reply);
    bool valid() const { return valid_; }
    bool established() const { return established_; }
    const std::string &error() const { return error_; }
    const Bytes &tk() const { return tk_; }
    const Bytes &gtk() const { return gtk_; }
    int gtk_index() const { return gtk_index_; }
    const Bytes &gtk_rsc() const { return gtk_rsc_; }
    const Bytes &association_rsn() const { return station_rsn_; }
    bool group_tkip() const { return station_rsn_.size()>7 && station_rsn_[7]==2; }
    /* Consumers reset CCMP packet numbers only when the corresponding key
     * generation changes, never simply because another EAPOL reply was sent. */
    u64 key_generation() const { return key_generation_; }
    u64 gtk_generation() const { return gtk_generation_; }

private:
    bool valid_, established_, pending_, replay_set_;
    Bytes master_, aa_, spa_, ap_rsn_, station_rsn_, fixed_snonce_;
    Bytes anonce_, snonce_, pending_kck_, pending_kek_, pending_tk_;
    Bytes kck_, kek_, tk_, gtk_, gtk_rsc_;
    Bytes last_frame_, last_reply_;
    u64 replay_, m1_replay_, key_generation_, gtk_generation_;
    int gtk_index_;
    std::string error_;
    Bytes reject(const char *message);
    void install_gtk(const Bytes &gtk, int index, const Bytes &rsc);
};

int wpa2_supplicant_tests();

} /* namespace wpa2 */
#endif
