#ifndef BK_WPA2_CCMP_H
#define BK_WPA2_CCMP_H
#include "common.h"

/* IEEE802.11 CCMP-128 MPDUs, without an FCS. The packet codec does not own
 * replay counters: callers check/update them per key and receive priority.
 * PV0 management/data, QoS and four-address headers are supported. */
namespace wpa2_ccmp {
struct Header {
    unsigned header_size,key_id,priority;
    u64 packet_number;
    bool management;
    Header():header_size(0),key_id(0),priority(0),packet_number(0),management(false) {}
};
/* Parse/validate a complete protected frame without authenticating it. */
bool inspect(const Bytes &wire,Header &header);
/* Exact16-byte TK,48-bit PN, key ID0..3. Encryption sets Protected and adds
 * the CCMP header/MIC. Decryption removes both and retains Protected in FC;
 * no unauthenticated plaintext is released. Failed calls clear their output.
 * Input/output may alias. PN zero is accepted by the codec, not recommended
 * for a new transmission: transmitter/replay state belongs to the caller. */
bool encrypt(const Bytes &tk,const Bytes &plain,u64 pn,unsigned key_id,Bytes &wire);
bool decrypt(const Bytes &tk,const Bytes &wire,Bytes &plain,Header *header=0);
}
#endif
