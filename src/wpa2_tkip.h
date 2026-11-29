#ifndef BK_WPA2_TKIP_H
#define BK_WPA2_TKIP_H
#include "common.h"

/* Legacy TKIP packet codec, without FCS. Replay windows, reassembly and
 * Michael-failure countermeasures belong to the caller. IEEE802.11i-2004
 * 8.3.2 and Annex H define the algorithms and known-answer tests. */
namespace wpa2_tkip {
enum Failure { NO_FAILURE, INVALID_FRAME, INVALID_KEY, BAD_ICV, BAD_MIC, FRAGMENTED_FRAME };
struct Header {
    unsigned header_size,key_id,priority;
    u64 packet_number;
    Header():header_size(0),key_id(0),priority(0),packet_number(0) {}
};
Bytes key_mix(const Bytes &tk,const Bytes &transmitter,u64 tsc);
Bytes michael(const Bytes &key,const Bytes &message);
bool inspect(const Bytes &wire,Header &header);
/* Hardware-level MPDU transform: payload already contains any guest-owned
 * Michael MIC. Decryption verifies ICV ONLY. Caller must authenticate the
 * reassembled MSDU with Michael before releasing it to a network stack. */
bool encrypt_mpdu(const Bytes &tk,const Bytes &plain,u64 tsc,unsigned key_id,Bytes &wire);
bool decrypt_mpdu(const Bytes &tk,const Bytes &wire,Bytes &plain,Header *header=0,Failure *failure=0);
/* Complete unfragmented MSDU transform: also adds/verifies the Michael MIC,
 * authenticating DA, SA, QoS priority and payload. mic_key is the direction's
 * 8-byte Michael key, tk is16 bytes. In-place buffers are supported; failure
 * clears output and does not release unauthenticated plaintext. */
bool encrypt(const Bytes &tk,const Bytes &mic_key,const Bytes &plain,u64 tsc,unsigned key_id,Bytes &wire);
/* keep_trailers retains the verified Michael8 + plaintext ICV4 for hardware
 * DMA layouts whose firmware strips those fields itself. */
bool decrypt(const Bytes &tk,const Bytes &mic_key,const Bytes &wire,Bytes &plain,Header *header=0,bool keep_trailers=false,Failure *failure=0);
}
#endif
