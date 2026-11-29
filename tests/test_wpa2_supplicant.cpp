#include "wpa2_supplicant.h"
#include "crypto_prims.h"
#include <stdio.h>

namespace wpa2 {
namespace {
const Bytes AP = H("020000000001"), STA = H("020000000002");
const Bytes ANONCE(32, 'A'), SNONCE(32, 'S'), GTK(16, 'G');
const char *PASS = "secret123", *SSID = "BekenSim";

struct Keys {
    Bytes kck, kek, tk;
    Keys(const Bytes &anonce = ANONCE, const Bytes &snonce = SNONCE) {
        ptk(pmk(PASS, SSID), AP, STA, anonce, snonce, kck, kek, tk);
    }
};
Bytes message3(const Keys &keys, const Bytes &plain, u64 replay = 2,
               const Bytes &anonce = ANONCE, u16 flags = 0x13ca,
               const Bytes &rsc = Bytes())
{
    return build_eapol_key(flags, replay, anonce,
        aes_key_wrap(keys.kek, pad_key_data(plain)), &keys.kck, 16, rsc);
}
Bytes signed_frame(Bytes frame, const Bytes &kck)
{
    frame.replace(81, 16, key_mic(kck, frame));
    return frame;
}
bool rejected_unchanged(Supplicant &s, const Bytes &frame)
{
    const Bytes tk = s.tk(), gtk = s.gtk(), rsc = s.gtk_rsc();
    const u64 pairgen = s.key_generation(), groupgen = s.gtk_generation();
    const int index = s.gtk_index();
    const bool established = s.established();
    bool reply = true;
    return s.on_message(frame, reply).empty() && !reply && !s.error().empty() &&
        tk == s.tk() && gtk == s.gtk() && rsc == s.gtk_rsc() &&
        pairgen == s.key_generation() && groupgen == s.gtk_generation() &&
        index == s.gtk_index() && established == s.established();
}
}

int wpa2_supplicant_tests()
{
    int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { printf("[FAIL] WPA2 station line%d: %s\n", __LINE__, #x); return -1; } } while (0)
    const Keys keys;
    const Bytes plain = RSN_IE() + gtk_kde(GTK);
    const Bytes m1 = build_eapol_key(0x008a, 1, ANONCE);
    const Bytes m3 = message3(keys, plain);

    /* Published crypto primitives are already tested by wpa2_selftests. These
     * tests exercise the independent authenticator/supplicant state machines. */
    Supplicant s(PASS, SSID, AP, STA, &SNONCE);
    Authenticator ap(PASS, SSID, AP, STA, &ANONCE, &GTK);
    CHECK(s.valid() && !s.established() && s.tk().empty() && s.gtk().empty());
    CHECK(s.key_generation() == 0 && s.gtk_generation() == 0);
    bool reply = false;
    Bytes outgoing = s.on_message(ap.start(), reply);
    CHECK(reply && !s.established());
    EapolKey parsed = parse_eapol_key(outgoing);
    CHECK(parsed.valid && parsed.key_info == 0x010a && parsed.key_len == 0);
    CHECK(parsed.nonce == SNONCE && parsed.key_data == RSN_IE() && parsed.replay == 1);
    CHECK(ct_equal(parsed.mic, key_mic(keys.kck, parsed.frame)));
    const Bytes first_m2 = outgoing;
    outgoing = ap.on_message(outgoing, reply);
    CHECK(reply && outgoing == m3 && !ap.done);
    outgoing = s.on_message(outgoing, reply);
    CHECK(reply && s.established() && s.tk() == ap.tk && s.gtk() == GTK);
    CHECK(s.gtk_index() == 1 && s.key_generation() == 1 && s.gtk_generation() == 1);
    parsed = parse_eapol_key(outgoing);
    CHECK(parsed.valid && parsed.key_info == 0x030a && parsed.key_len == 0);
    CHECK(parsed.nonce == Bytes(32, 0) && parsed.key_data.empty() && parsed.replay == 2);
    CHECK(ct_equal(parsed.mic, key_mic(keys.kck, parsed.frame)));
    const Bytes first_m4 = outgoing;
    CHECK(ap.on_message(outgoing, reply).empty() && !reply && ap.done);

    /* Raw PSK and passphrase representations must interoperate. */
    const Bytes raw_psk=upper(hexstr(pmk(PASS,SSID)));
    Supplicant raw_station(raw_psk,SSID,AP,STA,&SNONCE);
    Authenticator passphrase_ap(PASS,SSID,AP,STA,&ANONCE,&GTK);
    CHECK(raw_station.valid());
    outgoing=raw_station.on_message(passphrase_ap.start(),reply);
    CHECK(reply);
    outgoing=passphrase_ap.on_message(outgoing,reply);
    CHECK(reply);
    outgoing=raw_station.on_message(outgoing,reply);
    CHECK(reply && raw_station.established());
    passphrase_ap.on_message(outgoing,reply);
    CHECK(passphrase_ap.done && passphrase_ap.tk==raw_station.tk());
    Authenticator invalid_ap(Bytes(64,'g'),SSID,AP,STA,&ANONCE,&GTK);
    CHECK(invalid_ap.start().empty() && invalid_ap.state=="INVALID" && !invalid_ap.done);
    CHECK(!Supplicant(Bytes(64,'g'),SSID,AP,STA,&SNONCE).valid());
    CHECK(!passphrase_ap.start().empty() && !passphrase_ap.done && passphrase_ap.tk.empty());

    /* Independent AP/station state machines negotiate a 32-byte TKIP GTK
     * while retaining CCMP pairwise keys, exactly as mixed SDK APs do. */
    const Bytes mixed_gtk=Bytes(16,'T')+Bytes(8,'M')+Bytes(8,'R');
    const Bytes &mixed_ie=group_rsn_ie(true);
    CHECK(mixed_ie==H("30140100000fac020100000fac040100000fac020000"));
    const u64 mixed_rsc=0x010203040506ull;
    Authenticator mixed_ap(PASS,SSID,AP,STA,&ANONCE,&mixed_gtk,0,0,true,mixed_rsc);
    Supplicant mixed_station(PASS,SSID,AP,STA,&SNONCE,&mixed_ie);
    outgoing=mixed_station.on_message(mixed_ap.start(),reply);
    CHECK(reply && mixed_station.group_tkip());
    outgoing=mixed_ap.on_message(outgoing,reply);
    CHECK(reply && parse_eapol_key(outgoing).key_len==16);
    outgoing=mixed_station.on_message(outgoing,reply);
    CHECK(reply && mixed_station.established() && mixed_station.gtk()==mixed_gtk);
    CHECK(mixed_station.gtk_rsc()==p64le(mixed_rsc));
    mixed_ap.on_message(outgoing,reply);
    CHECK(mixed_ap.done && mixed_ap.tk==mixed_station.tk());
    Authenticator short_group(PASS,SSID,AP,STA,&ANONCE,&GTK,0,0,true);
    Authenticator long_group(PASS,SSID,AP,STA,&ANONCE,&mixed_gtk);
    CHECK(short_group.start().empty() && long_group.start().empty());
    const Bytes short_nonce(31,'N');
    Authenticator bad_nonce(PASS,SSID,AP,STA,&short_nonce,&GTK);
    CHECK(bad_nonce.start().empty());
    Authenticator generated_group(PASS,SSID,AP,STA,&ANONCE,0,0,0,true);
    CHECK(generated_group.gtk.size()==32 && !generated_group.start().empty());
    Authenticator oversized_rsc(PASS,SSID,AP,STA,&ANONCE,&mixed_gtk,0,0,true,0x1000000000000ull);
    CHECK(oversized_rsc.start().empty());

    /* Idempotent M3 retransmission and a retransmission with an incremented
     * authenticated replay counter both leave pairwise/group PN generations. */
    CHECK(s.on_message(m3, reply) == first_m4 && reply);
    CHECK(s.key_generation() == 1 && s.gtk_generation() == 1);
    outgoing = s.on_message(message3(keys, plain, 3), reply);
    CHECK(reply && parse_eapol_key(outgoing).replay == 3);
    CHECK(s.key_generation() == 1 && s.gtk_generation() == 1);
    CHECK(rejected_unchanged(s, m3));
    CHECK(rejected_unchanged(s, m1));
    Bytes altered = message3(keys, plain, 3);
    altered[81] ^= 1;
    CHECK(rejected_unchanged(s, altered));

    /* A malformed or unauthenticated packet must not consume a replay counter
     * or mutate pending keys: the original correct M3 still succeeds after
     * every rejection. */
    Supplicant pending(PASS, SSID, AP, STA, &SNONCE);
    CHECK(pending.on_message(m1, reply) == first_m2 && reply);
    CHECK(pending.on_message(m1, reply) == first_m2 && reply);
    CHECK(rejected_unchanged(pending, build_eapol_key(0x008a, 1, Bytes(32, 'B'))));
    CHECK(rejected_unchanged(pending, build_eapol_key(0x008a, 0, ANONCE)));
    CHECK(rejected_unchanged(pending, message3(keys, plain, 1)));
    CHECK(rejected_unchanged(pending, message3(keys, plain, 2, Bytes(32, 'B'))));
    for (unsigned bit = 0; bit < 16; ++bit)
        CHECK(rejected_unchanged(pending, message3(keys, plain, 2, ANONCE, u16(0x13ca ^ (1u << bit)))));
    altered = m3; altered[81] ^= 1;
    CHECK(rejected_unchanged(pending, altered));
    altered = m3; altered[8] = 32;
    CHECK(rejected_unchanged(pending, signed_frame(altered, keys.kck)));
    altered = m3; altered[110] ^= 1;
    CHECK(rejected_unchanged(pending, signed_frame(altered, keys.kck)));
    CHECK(rejected_unchanged(pending, message3(keys, gtk_kde(GTK))));
    CHECK(rejected_unchanged(pending, message3(keys, RSN_IE())));
    CHECK(rejected_unchanged(pending, message3(keys, RSN_IE() + RSN_IE() + gtk_kde(GTK))));
    CHECK(rejected_unchanged(pending, message3(keys, plain + gtk_kde(GTK))));
    altered = RSN_IE(); altered[20] = 1;
    CHECK(rejected_unchanged(pending, message3(keys, altered + gtk_kde(GTK))));
    CHECK(rejected_unchanged(pending, message3(keys, RSN_IE() + gtk_kde(Bytes(15, 'G')))));
    altered = gtk_kde(GTK); altered[6] = 9;
    CHECK(rejected_unchanged(pending, message3(keys, RSN_IE() + altered)));
    altered = gtk_kde(GTK); altered[7] = 1;
    CHECK(rejected_unchanged(pending, message3(keys, RSN_IE() + altered)));
    CHECK(rejected_unchanged(pending, message3(keys, plain + H("dd00aa0000000000"))));
    CHECK(rejected_unchanged(pending, message3(keys, plain + H("dd04000fac09"))));
    CHECK(rejected_unchanged(pending, message3(keys, plain + H("01ff"))));
    CHECK(pending.on_message(m3, reply) == first_m4 && reply && pending.established());

    /* MIC covers the declared EAPOL body only; padding outside it is ignored,
     * but a partial body or inconsistent Key Data Length is never accepted. */
    CHECK(parse_eapol_key(m3 + Bytes(20, 'P')).frame == m3);
    for (size_t i = 0; i < m3.size(); ++i)
        CHECK(!parse_eapol_key(m3.substr(0, i)).valid);
    altered = m3; altered[2] = 0; altered[3] = 94;
    CHECK(!parse_eapol_key(altered).valid);
    altered = m3; altered[97] = char(0xff); altered[98] = char(0xff);
    CHECK(!parse_eapol_key(altered).valid);
    altered = m3; altered[98] = 0;
    CHECK(!parse_eapol_key(altered).valid);
    altered = m3; altered[0] = 0;
    CHECK(!parse_eapol_key(altered).valid);
    altered[0] = 4;
    CHECK(!parse_eapol_key(altered).valid);
    altered = m3; altered[1] = 0;
    CHECK(!parse_eapol_key(altered).valid);
    altered = m3; altered[4] = char(254);
    CHECK(!parse_eapol_key(altered).valid);
    altered = m3; altered[0] = 1;
    CHECK(parse_eapol_key(altered).valid);
    altered[0] = 3;
    CHECK(parse_eapol_key(altered).valid);
    CHECK(key_mic(keys.kck, Bytes(98, 0)).empty());
    CHECK(key_mic(Bytes(15, 0), m3).empty());
    bool ok = true;
    CHECK(aes_key_wrap(Bytes(15, 0), Bytes(16, 0)).empty());
    CHECK(aes_key_wrap(keys.kek, Bytes(8, 0)).empty());
    CHECK(aes_key_wrap(keys.kek, Bytes(17, 0)).empty());
    CHECK(aes_key_unwrap(keys.kek, Bytes(16, 0), ok).empty() && !ok);
    CHECK(aes_key_unwrap(Bytes(15, 0), Bytes(24, 0), ok).empty() && !ok);

    /* Authenticated group-key rotation, replay and KRACK-style repetition.
     * Group rekey never replaces the installed pairwise key. */
    const Bytes next_gtk(16, 'N'), rsc = H("0504030201000000");
    const Bytes group = build_eapol_key(0x1382, 10, Bytes(),
        aes_key_wrap(keys.kek, pad_key_data(gtk_kde(next_gtk, 2))), &keys.kck, 0, rsc);
    outgoing = s.on_message(group, reply);
    CHECK(reply && s.established() && s.gtk() == next_gtk && s.gtk_index() == 2);
    CHECK(s.tk() == keys.tk && s.key_generation() == 1 && s.gtk_generation() == 2);
    CHECK(s.gtk_rsc() == rsc && parse_eapol_key(outgoing).key_info == 0x0302);
    CHECK(parse_eapol_key(outgoing).replay == 10);
    CHECK(ct_equal(parse_eapol_key(outgoing).mic, key_mic(keys.kck, outgoing)));
    CHECK(s.on_message(group, reply) == outgoing && reply && s.gtk_generation() == 2);
    const Bytes group_again = build_eapol_key(0x1382, 11, Bytes(),
        aes_key_wrap(keys.kek, pad_key_data(gtk_kde(next_gtk, 2))), &keys.kck);
    CHECK(!s.on_message(group_again, reply).empty() && reply);
    CHECK(s.gtk_rsc() == rsc && s.gtk_generation() == 2 && s.key_generation() == 1);
    CHECK(rejected_unchanged(s, group));
    altered = group_again; altered[8] = 32; altered[16] = 12;
    CHECK(rejected_unchanged(s, signed_frame(altered, keys.kck)));
    altered = group_again; altered[16] = 12; altered[81] ^= 1;
    CHECK(rejected_unchanged(s, altered));
    CHECK(rejected_unchanged(s, build_eapol_key(0x1382, 12, Bytes(),
        aes_key_wrap(keys.kek, pad_key_data(plain)), &keys.kck)));
    Supplicant fresh(PASS, SSID, AP, STA, &SNONCE);
    CHECK(rejected_unchanged(fresh, group));
    CHECK(rejected_unchanged(fresh, m3));

    /* Pairwise rekey keeps the existing data key usable until M3 passes.
     * A new ANonce changes the PTK; identical PTK material is not reinstalled. */
    const Bytes next_anonce(32, 'B');
    const Keys next_keys(next_anonce);
    CHECK(!s.on_message(build_eapol_key(0x008a, 12, next_anonce), reply).empty() && reply);
    CHECK(s.established() && s.tk() == keys.tk && s.key_generation() == 1);
    CHECK(rejected_unchanged(s, message3(keys, plain, 13)));
    outgoing = s.on_message(message3(next_keys, RSN_IE() + gtk_kde(next_gtk, 2), 13, next_anonce), reply);
    CHECK(reply && s.tk() == next_keys.tk && s.key_generation() == 2 && s.gtk_generation() == 2);
    CHECK(ct_equal(parse_eapol_key(outgoing).mic, key_mic(next_keys.kck, outgoing)));
    CHECK(!s.on_message(build_eapol_key(0x008a, 14, next_anonce), reply).empty() && reply);
    CHECK(!s.on_message(message3(next_keys, RSN_IE() + gtk_kde(next_gtk, 2), 15, next_anonce), reply).empty() && reply);
    CHECK(s.key_generation() == 2 && s.gtk_generation() == 2 && s.gtk_rsc() == rsc);

    /* The selected AP RSN is bound into M3 validation, including its replay
     * capabilities. The station advertises its own negotiated CCMP/PSK IE. */
    Bytes ap_rsn = RSN_IE(); ap_rsn[20] = 0x0c;
    Supplicant advertised(PASS, SSID, AP, STA, &SNONCE, &ap_rsn);
    CHECK(advertised.valid());
    CHECK(advertised.on_message(m1, reply) == first_m2 && reply);
    CHECK(rejected_unchanged(advertised, m3));
    CHECK(!advertised.on_message(message3(keys, ap_rsn + gtk_kde(GTK)), reply).empty() && reply);
    ap_rsn[20] = 0x40;
    CHECK(!Supplicant(PASS, SSID, AP, STA, &SNONCE, &ap_rsn).valid());
    ap_rsn = RSN_IE(); ap_rsn[7] = 2;
    CHECK(Supplicant(PASS, SSID, AP, STA, &SNONCE, &ap_rsn).valid());
    /* Unmodified SDK beacons: ESP32 offers optional PMF/BIP, NONOS305 uses
     * TKIP group traffic and offers CCMP + TKIP pairwise. Select CCMP/PSK,
     * decline optional PMF and bind the original offer into authenticated M3. */
    const Bytes sdk32=H("301a0100000fac040100000fac040100000fac0280000000000fac06");
    const Bytes sdk8266=H("30180100000fac020200000fac04000fac020100000fac020000");
    CHECK(station_rsn_ie(sdk32)==RSN_IE());
    CHECK(station_rsn_ie(sdk8266)==ap_rsn);
    for(unsigned n=0;n<2;++n) {
        const Bytes &advertised_ie=n?sdk8266:sdk32;
        const Bytes gtk(n?32:16,'G');
        Supplicant selected(PASS,SSID,AP,STA,&SNONCE,&advertised_ie);
        CHECK(selected.valid() && selected.group_tkip()==bool(n));
        outgoing=selected.on_message(m1,reply);
        CHECK(reply && parse_eapol_key(outgoing).key_data==selected.association_rsn());
        CHECK(selected.association_rsn()==(n?ap_rsn:RSN_IE()));
        CHECK(rejected_unchanged(selected,message3(keys,advertised_ie+gtk_kde(Bytes(n?16:32,'G')))));
        const Bytes selected_m3=message3(keys,advertised_ie+gtk_kde(gtk));
        CHECK(!selected.on_message(selected_m3,reply).empty() && reply && selected.established());
        CHECK(selected.tk()==keys.tk && selected.gtk()==gtk && selected.gtk_generation()==1);
        CHECK(!selected.on_message(selected_m3,reply).empty() && reply && selected.gtk_generation()==1);
        const Bytes new_group=build_eapol_key(0x1382,3,Bytes(),
            aes_key_wrap(keys.kek,pad_key_data(gtk_kde(gtk,2))),&keys.kck,n?32:16,rsc);
        CHECK(!selected.on_message(new_group,reply).empty() && reply && selected.gtk_index()==2 && selected.gtk_generation()==1);
        for(unsigned length=0;length<advertised_ie.size();++length)
            CHECK(station_rsn_ie(advertised_ie.substr(0,length)).empty());
    }
    altered=sdk32;altered[20]|=0x40;CHECK(station_rsn_ie(altered).empty());
    altered=sdk32;altered[20]=0;CHECK(station_rsn_ie(altered).empty()); // BIP without MFPC
    altered=sdk32;altered[21]=0x20;CHECK(station_rsn_ie(altered).empty());
    altered=sdk32;altered[27]=7;CHECK(station_rsn_ie(altered).empty());
    altered=sdk8266;altered[8]=0;CHECK(station_rsn_ie(altered).empty());
    altered=sdk8266;altered[8]=char(255);CHECK(station_rsn_ie(altered).empty());
    altered=sdk8266;altered[13]=2;CHECK(station_rsn_ie(altered).empty()); // TKIP-only pairwise
    altered=sdk8266;altered[23]=8;CHECK(station_rsn_ie(altered).empty()); // SAE-only AKM
    altered=sdk8266;altered[7]=1;CHECK(station_rsn_ie(altered).empty()); // WEP group
    CHECK(!Supplicant("short", SSID, AP, STA).valid());
    CHECK(!Supplicant(PASS, "", AP, STA).valid());
    CHECK(!Supplicant(PASS, SSID, Bytes(5, 'A'), STA).valid());
    CHECK(!Supplicant(PASS, SSID, AP, AP).valid());
    CHECK(!Supplicant(PASS, SSID, H("ffffffffffff"), STA).valid());
    const Bytes invalid_nonce(31, 'S');
    CHECK(!Supplicant(PASS, SSID, AP, STA, &invalid_nonce).valid());
    CHECK(rejected_unchanged(fresh, build_eapol_key(0x008a, 1)));
    CHECK(rejected_unchanged(fresh, build_eapol_key(0x008a, 1, ANONCE, H("ddff"))));
    CHECK(!fresh.on_message(build_eapol_key(0x008a, 1, ANONCE,
        H("dd14000fac04") + Bytes(16, 'P')), reply).empty() && reply);
    CHECK(!fresh.on_message(m3, reply).empty() && reply && fresh.established());
    printf("WPA2 station: %d checks passed\n", checks);
    return checks;
#undef CHECK
}
} /* namespace wpa2 */

#ifdef WPA2_SUPPLICANT_TEST_MAIN
int main() { return wpa2::wpa2_supplicant_tests() < 0 ? 1 : 0; }
#endif
