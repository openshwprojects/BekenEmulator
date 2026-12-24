#include "tuyamcu.h"

#include <stdio.h>
#include <stdlib.h>

namespace tuyamcu {

u8 checksum(const Bytes &data)
{
    u32 s = 0;
    for (size_t i = 0; i < data.size(); i++)
        s += (u8)data[i];
    return (u8)(s & 0xFF);
}

Bytes build_frame(u8 cmd, const Bytes &payload, u8 version)
{
    Bytes body;
    body += (char)0x55;
    body += (char)0xAA;
    body += (char)version;
    body += (char)cmd;
    body += (char)((payload.size() >> 8) & 0xFF);
    body += (char)(payload.size() & 0xFF);
    body += payload;
    body += (char)checksum(body);
    return body;
}

Bytes encode_dp(int dp_id, u8 dp_type, long long value, const std::string &svalue)
{
    Bytes data;
    if (dp_type == DP_VALUE) {
        /* 4-byte big-endian, signed */
        u32 v = (u32)(s32)value;
        data = p32be(v);
    } else if (dp_type == DP_BOOL || dp_type == DP_ENUM) {
        data += (char)(u8)(value & 0xFF);
    } else if (dp_type == DP_BITMAP) {
        long long v = value;
        int n = v <= 0xFF ? 1 : (v <= 0xFFFF ? 2 : 4);
        for (int i = n - 1; i >= 0; i--)
            data += (char)(u8)((v >> (8 * i)) & 0xFF);
    } else if (dp_type == DP_STRING) {
        data = svalue;
    }
    Bytes out;
    out += (char)(u8)(dp_id & 0xFF);
    out += (char)(u8)(dp_type & 0xFF);
    out += (char)((data.size() >> 8) & 0xFF);
    out += (char)(data.size() & 0xFF);
    out += data;
    return out;
}

/* The longest payload a frame may announce. The length field is 16 bits wide, but an MCU
 * drops a header that announces more than its receive buffer holds, and this is the buffer
 * of the simulated one: room for a 1024-byte firmware-update chunk behind its 4-byte offset,
 * and as much again. A header that claims more is taken for line noise that happened to
 * read 55 AA; none of the commands this MCU answers comes near it. */
static const size_t MAX_PAYLOAD = 2048;

/* Unlike src/tuyamcu.py, which waited for whatever length a header announced and threw a
 * frame that failed its checksum away whole, this resynchronises: one damaged or imagined
 * header used to cost every frame behind it, up to 64 KB of them. */
std::vector<Frame> Parser::feed(const Bytes &data)
{
    buf_ += data;
    std::vector<Frame> frames;
    size_t at = 0; /* everything before this is dealt with */
    for (;;) {
        const size_t header = buf_.find("\x55\xAA", at, 2);
        if (header == std::string::npos) {
            /* no header in what is left: only a last 0x55 can still turn into one */
            at = at < buf_.size() && (u8)buf_[buf_.size() - 1] == 0x55 ? buf_.size() - 1 : buf_.size();
            break;
        }
        at = header;
        if (buf_.size() - at < 6)
            break;
        const size_t ln = ((size_t)(u8)buf_[at + 4] << 8) | (u8)buf_[at + 5];
        if (ln > MAX_PAYLOAD) {
            at += 2; /* not a frame: the next header may start right behind this one */
            continue;
        }
        const size_t total = 6 + ln + 1;
        if (buf_.size() - at < total)
            break;
        const Bytes raw = buf_.substr(at, total);
        const bool ok = checksum(raw.substr(0, total - 1)) == (u8)raw[total - 1];
        frames.push_back(Frame((u8)raw[2], (u8)raw[3], raw.substr(6, ln), ok));
        /* A frame that fails its checksum is reported, once, and then only its header is
         * given up: a length that noise wrote, or damaged, reaches over the frames that
         * follow, and those are still to be found. */
        at += ok ? total : 2;
    }
    buf_.erase(0, at);
    return frames;
}

Slave::Slave(const std::string &product_key, const std::string &version, bool raw_product)
    : heartbeats(0), handshake_done(false), injected(0), product_key_(product_key),
      version_(version), raw_product_(raw_product)
{
}

void Slave::set_dp(int id, u8 type, long long ivalue, const std::string &svalue)
{
    DpSpec s;
    s.type = type;
    s.ivalue = ivalue;
    s.svalue = svalue;
    dps_[id] = s;
}

void Slave::add_inject(const Bytes &blob) { injects_.push_back(blob); }

Bytes Slave::raw_product_payload() const
{
    Bytes pid = bytes_n(16, 0);
    for (size_t i = 0; i < product_key_.size() && i < 16; i++)
        pid[i] = product_key_[i];
    Bytes ver = version_.substr(0, 8);
    return pid + ver;
}

std::vector<Bytes> Slave::reply(const Frame &frame)
{
    std::vector<Bytes> out;
    if (!frame.valid)
        return out;
    seen.push_back(frame.cmd);
    u8 c = frame.cmd;
    if (c == CMD_HEARTBEAT) {
        u8 state = heartbeats == 0 ? 0x00 : 0x01;
        heartbeats++;
        out.push_back(build_frame(CMD_HEARTBEAT, Bytes(1, (char)state)));
        return out;
    }
    if (c == CMD_QUERY_PRODUCT) {
        if (raw_product_) {
            out.push_back(build_frame(CMD_QUERY_PRODUCT, raw_product_payload()));
        } else {
            std::string js = strf("{\"p\":\"%s\",\"v\":\"%s\"}", product_key_.c_str(), version_.c_str());
            out.push_back(build_frame(CMD_QUERY_PRODUCT, js));
        }
        return out;
    }
    if (c == CMD_MCU_CONF) {
        out.push_back(build_frame(CMD_MCU_CONF, Bytes()));
        return out;
    }
    if (c == CMD_QUERY_STATE) {
        handshake_done = true;
        for (std::map<int, DpSpec>::iterator it = dps_.begin(); it != dps_.end(); ++it)
            out.push_back(build_frame(CMD_STATE, encode_dp(it->first, it->second.type, it->second.ivalue, it->second.svalue)));
        return out;
    }
    return out;
}

std::vector<Bytes> Slave::react(const Frame &frame)
{
    bool was_done = handshake_done;
    std::vector<Bytes> out = reply(frame);
    if (was_done && !injects_.empty()) {
        for (size_t i = 0; i < injects_.size(); i++)
            out.push_back(injects_[i]);
        injected += (int)injects_.size();
        injects_.clear();
    }
    return out;
}

Bytes Slave::react_stream(const Bytes &data)
{
    Bytes out;
    std::vector<Frame> frames = parser_.feed(data);
    for (size_t i = 0; i < frames.size(); i++) {
        std::vector<Bytes> r = react(frames[i]);
        for (size_t j = 0; j < r.size(); j++)
            out += r[j];
    }
    return out;
}

static void ts_by(Bytes &b, const Bytes &s) { b += p32le((u32)s.size()); b += s; }
/* The bounded readers of common.h: on a snapshot cut short or damaged they return zeros
 * and leave `p` at SNAP_BAD for the caller to see. */
static u32 tg_u32(const Bytes &b, size_t &p) { return snap_u32(b, p); }
static u8 tg_u8(const Bytes &b, size_t &p) { return (u8)snap_u8(b, p); }
static Bytes tg_by(const Bytes &b, size_t &p) { return snap_bytes(b, p); }

void Slave::serialize(Bytes &b) const
{
    ts_by(b, product_key_);
    ts_by(b, version_);
    b += (char)(raw_product_ ? 1 : 0);
    b += p32le((u32)dps_.size());
    for (std::map<int, DpSpec>::const_iterator it = dps_.begin(); it != dps_.end(); ++it) {
        b += p32le((u32)it->first);
        b += (char)it->second.type;
        b += p64le((u64)it->second.ivalue);
        ts_by(b, it->second.svalue);
    }
    ts_by(b, parser_.pending());
    b += p32le((u32)heartbeats);
    b += p32le((u32)seen.size());
    for (size_t i = 0; i < seen.size(); i++)
        b += (char)seen[i];
    b += p32le((u32)injects_.size());
    for (size_t i = 0; i < injects_.size(); i++)
        ts_by(b, injects_[i]);
    b += (char)(handshake_done ? 1 : 0);
    b += p32le((u32)injected);
}

Slave *Slave::deserialize(const Bytes &b, size_t &p)
{
    std::string key = tg_by(b, p);
    std::string ver = tg_by(b, p);
    bool raw = tg_u8(b, p) != 0;
    Slave *s = new Slave(key, ver, raw);
    u32 n = snap_count(b, p, 17); /* id, type, value, string length */
    for (u32 i = 0; i < n; i++) {
        int id = (int)tg_u32(b, p);
        DpSpec d;
        d.type = tg_u8(b, p);
        d.ivalue = (long long)snap_u64(b, p);
        d.svalue = tg_by(b, p);
        s->dps_[id] = d;
    }
    s->parser_.set_pending(tg_by(b, p));
    s->heartbeats = (int)tg_u32(b, p);
    n = snap_count(b, p, 1);
    for (u32 i = 0; i < n; i++)
        s->seen.push_back(tg_u8(b, p));
    n = snap_count(b, p, 4);
    for (u32 i = 0; i < n; i++)
        s->injects_.push_back(tg_by(b, p));
    s->handshake_done = tg_u8(b, p) != 0;
    s->injected = (int)tg_u32(b, p);
    return s;
}

/* ------------------------------------------------------------- self-tests */
static int g_checks;
static void ck(bool cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
    g_checks++;
    printf("  [PASS] %s\n", msg);
}
/* The way the Beken UART hands bytes over: one feed() per byte. */
static std::vector<Frame> feed_each_byte(Parser &p, const Bytes &data)
{
    std::vector<Frame> all;
    for (size_t i = 0; i < data.size(); i++) {
        std::vector<Frame> got = p.feed(data.substr(i, 1));
        all.insert(all.end(), got.begin(), got.end());
    }
    return all;
}

int tuyamcu_selftests()
{
    g_checks = 0;
    printf("== TuyaMCU codec ==\n");
    /* The real heartbeat the firmware emits, captured from an emulated dump. */
    Bytes HB = H("55aa00000000ff");
    ck(build_frame(CMD_HEARTBEAT) == HB, "build heartbeat == captured 55 AA 00 00 00 00 FF");
    ck(checksum(bhead(HB, (long long)HB.size() - 1)) == (u8)HB[HB.size() - 1], "captured heartbeat checksum verifies");

    {
        Parser p;
        std::vector<Frame> fr = p.feed(HB);
        ck(fr.size() == 1 && fr[0].cmd == CMD_HEARTBEAT && fr[0].valid, "parse captured heartbeat -> one valid cmd 0x00 frame");
    }
    {
        struct { u8 cmd; Bytes pl; } cases[] = {
            {CMD_HEARTBEAT, Bytes()}, {CMD_QUERY_PRODUCT, Bytes()}, {CMD_MCU_CONF, Bytes()},
            {CMD_STATE, H("0101000101")}, {CMD_QUERY_STATE, Bytes()}, {CMD_SET_TIME, bytes_n(8)}};
        for (int i = 0; i < 6; i++) {
            Bytes raw = build_frame(cases[i].cmd, cases[i].pl);
            Parser pp;
            std::vector<Frame> got = pp.feed(raw);
            ck(got.size() == 1 && got[0].cmd == cases[i].cmd && got[0].payload == cases[i].pl && got[0].valid,
               strf("round-trip cmd 0x%02X, %d-byte payload", cases[i].cmd, (int)cases[i].pl.size()).c_str());
        }
    }
    {
        Bytes bad = build_frame(CMD_QUERY_PRODUCT, "x");
        bad[bad.size() - 1] = (char)((u8)bad[bad.size() - 1] ^ 0xFF);
        Parser pp;
        std::vector<Frame> fr = pp.feed(bad);
        ck(fr.size() == 1 && !fr[0].valid, "bad checksum -> Frame.valid == False");
    }
    {
        Parser p;
        Bytes whole = build_frame(CMD_QUERY_STATE, H("AABB"));
        bool a = p.feed(bhead(whole, 4)).empty();
        bool b = p.feed(bfrom(whole, 4)).size() == 1;
        ck(a && b, "frame split across two feeds reassembles");
    }
    {
        Parser p;
        Bytes in = Bytes("\x00\xffgarbage", 9) + build_frame(CMD_HEARTBEAT) + build_frame(CMD_QUERY_PRODUCT);
        std::vector<Frame> fr = p.feed(in);
        ck(fr.size() == 2 && fr[0].cmd == CMD_HEARTBEAT && fr[1].cmd == CMD_QUERY_PRODUCT,
           "junk skipped; two concatenated frames both parse");
    }
    {
        /* Noise that reads as a header announcing 65535 bytes: nothing of the kind is coming. */
        Bytes in = H("55aa0000ffff") + HB + build_frame(CMD_QUERY_PRODUCT);
        Parser p, q;
        std::vector<Frame> fr = p.feed(in);
        ck(fr.size() == 2 && fr[0].cmd == CMD_HEARTBEAT && fr[0].valid && fr[1].cmd == CMD_QUERY_PRODUCT && fr[1].valid,
           "a header announcing more than any frame holds is skipped; the frames behind it parse");
        ck(feed_each_byte(q, in) == fr && p.pending().empty() && q.pending().empty(),
           "...the same when the bytes arrive one at a time, and nothing is left waiting");
    }
    {
        /* A real frame whose length byte was damaged on the wire: 1 byte of payload now
         * claims 15, which reaches over the two heartbeats behind it. */
        Bytes torn = build_frame(CMD_WIFI_STATE, Bytes(1, (char)0x04));
        torn[5] = (char)0x0F;
        Bytes in = torn + HB + HB + build_frame(CMD_QUERY_STATE);
        Parser p, q;
        std::vector<Frame> fr = p.feed(in);
        ck(fr.size() == 4 && !fr[0].valid && fr[0].cmd == CMD_WIFI_STATE && fr[1].valid && fr[1].cmd == CMD_HEARTBEAT
               && fr[2].valid && fr[2].cmd == CMD_HEARTBEAT && fr[3].valid && fr[3].cmd == CMD_QUERY_STATE,
           "a frame that fails its checksum is reported once; the frames its length reached over still parse");
        ck(feed_each_byte(q, in) == fr, "...the same when the bytes arrive one at a time");
    }
    {
        Bytes largest = build_frame(CMD_STATE, Bytes(MAX_PAYLOAD, 'x'));
        Bytes larger = build_frame(CMD_STATE, Bytes(MAX_PAYLOAD + 1, 'x'));
        Parser p, q;
        std::vector<Frame> one = p.feed(largest + HB), other = q.feed(larger + HB);
        ck(one.size() == 2 && one[0].valid && one[0].payload.size() == MAX_PAYLOAD && one[1].cmd == CMD_HEARTBEAT,
           "the longest payload a frame may announce still parses");
        ck(other.size() == 1 && other[0].cmd == CMD_HEARTBEAT && other[0].valid,
           "one byte more is not a frame, and does not hide the one behind it");
    }
    ck(encode_dp(1, DP_BOOL, 1) == H("0101000101"), "encode_dp bool -> dp1 type01 len0001 data01");
    ck(encode_dp(2, DP_VALUE, 40) == H("0202000400000028"), "encode_dp value 40 -> 4-byte big-endian 0x00000028");

    printf("== simulated MCU reactions to the module's startup queries ==\n");
    {
        Slave mcu("keyabcdefgh12345", "1.0.0");
        mcu.set_dp(1, DP_BOOL, 1);
        mcu.set_dp(2, DP_VALUE, 40);
        /* one(cmd): react to a module frame, then parse the joined responses. */
#define ONE(cmd, pl) Parser().feed(join_bytes(mcu.react(Frame(0, (cmd), (pl)))))
        {
            /* heartbeat -> a valid 0x00 ACK; first payload 0x00 then 0x01. */
            std::vector<Frame> f = ONE(CMD_HEARTBEAT, Bytes());
            ck(f.size() == 1 && f[0].cmd == CMD_HEARTBEAT && f[0].valid && f[0].payload == Bytes(1, '\0'),
               "heartbeat -> valid ACK, first payload 0x00");
        }
        {
            std::vector<Frame> f = ONE(CMD_HEARTBEAT, Bytes());
            ck(!f.empty() && f[0].payload == Bytes(1, (char)0x01), "second heartbeat -> payload 0x01 (running)");
        }
        {
            /* product query -> 0x01 with the JSON product record. */
            std::vector<Frame> f = ONE(CMD_QUERY_PRODUCT, Bytes());
            ck(f.size() == 1 && f[0].cmd == CMD_QUERY_PRODUCT && f[0].valid
                   && contains(f[0].payload, "\"p\":\"keyabcdefgh12345\"")
                   && contains(f[0].payload, "\"v\":\"1.0.0\""),
               "query-product -> valid 0x01 JSON with product key and version");
        }
        {
            /* a slave told upfront to use the raw form (TuyaOS 3.x) answers 0x01
             * with the 16-byte id + short version, 16..24 bytes total. */
            Slave rawmcu("keyabcdefgh12345", "1.0.0", true);
            std::vector<Frame> rf = Parser().feed(join_bytes(rawmcu.react(Frame(0, CMD_QUERY_PRODUCT, Bytes()))));
            ck(rf.size() == 1 && rf[0].cmd == CMD_QUERY_PRODUCT && rf[0].valid
                   && rf[0].payload.size() >= 16 && rf[0].payload.size() <= 24
                   && bhead(rf[0].payload, 16) == Bytes("keyabcdefgh12345") && bfrom(rf[0].payload, 16) == Bytes("1.0.0"),
               "raw_product slave -> raw 16-byte id + version (16..24 bytes)");
        }
        {
            /* working-mode query -> 0x02 (empty payload here). */
            std::vector<Frame> f = ONE(CMD_MCU_CONF, Bytes());
            ck(f.size() == 1 && f[0].cmd == CMD_MCU_CONF && f[0].valid && f[0].payload.empty(),
               "query-working-mode -> valid empty 0x02");
        }
        {
            /* query-state -> one 0x07 report per configured DP, each a valid frame. */
            std::vector<Frame> f = ONE(CMD_QUERY_STATE, Bytes());
            bool all_ok = true;
            for (size_t i = 0; i < f.size(); i++)
                all_ok = all_ok && f[i].cmd == CMD_STATE && f[i].valid;
            ck(f.size() == 2 && all_ok, "query-state -> two valid 0x07 DP reports");
            ck(f[0].payload == encode_dp(1, DP_BOOL, 1) && f[1].payload == encode_dp(2, DP_VALUE, 40),
               "0x07 reports carry the configured DP values, dp-id ordered");
        }
#undef ONE
        /* a Wi-Fi-state report from the module needs no answer. */
        ck(mcu.react(Frame(0, CMD_WIFI_STATE, Bytes(1, (char)0x04))).empty(), "module Wi-Fi-state report -> no response");
        /* an invalid frame is ignored. */
        ck(mcu.react(Frame(0, CMD_HEARTBEAT, Bytes(), false)).empty(), "invalid frame -> no response");
    }
    {
        /* the full module startup sequence, driven through react_stream in order. */
        Slave mcu2;
        Bytes stream = build_frame(CMD_HEARTBEAT) + build_frame(CMD_QUERY_PRODUCT)
                       + build_frame(CMD_MCU_CONF) + build_frame(CMD_QUERY_STATE);
        Bytes out = mcu2.react_stream(stream);
        std::vector<Frame> outf = Parser().feed(out);
        bool all_valid = true;
        for (size_t i = 0; i < outf.size(); i++)
            all_valid = all_valid && outf[i].valid;
        ck(outf.size() == 3 && outf[0].cmd == CMD_HEARTBEAT && outf[1].cmd == CMD_QUERY_PRODUCT
               && outf[2].cmd == CMD_MCU_CONF && all_valid,
           "full startup sequence -> ACK, product, working-mode (no DPs configured)");
        ck(mcu2.seen.size() == 4 && mcu2.seen[0] == CMD_HEARTBEAT && mcu2.seen[1] == CMD_QUERY_PRODUCT
               && mcu2.seen[2] == CMD_MCU_CONF && mcu2.seen[3] == CMD_QUERY_STATE,
           "slave recorded every module command it reacted to, in order");
    }

    printf("== MCU-initiated (injected) traffic ==\n");
    {
        Bytes ACK_BOOT = build_frame(CMD_HEARTBEAT, Bytes(1, '\0'));
        Bytes ACK_RUN = build_frame(CMD_HEARTBEAT, Bytes(1, (char)0x01));
        Bytes ASK_TIME = build_frame(CMD_SET_TIME);
        Bytes JUNK = H("DEADBEEF");
        Slave mcu3;
        mcu3.add_inject(ASK_TIME);
        mcu3.add_inject(JUNK);
        ck(mcu3.react_stream(HB) == ACK_BOOT && mcu3.injected == 0, "no inject before the handshake (heartbeat)");
        mcu3.react_stream(build_frame(CMD_QUERY_PRODUCT) + build_frame(CMD_MCU_CONF));
        ck(mcu3.injected == 0 && !mcu3.handshake_done, "still no inject after product / working-mode");
        ck(mcu3.react_stream(build_frame(CMD_QUERY_STATE)) == Bytes() && mcu3.handshake_done && mcu3.injected == 0,
           "0x08 completes the handshake but does not itself carry the injects");
        ck(mcu3.react_stream(HB) == ACK_RUN + ASK_TIME + JUNK && mcu3.injected == 2,
           "next module frame carries ACK + every inject, in the given order");
        ck(mcu3.react_stream(HB) == ACK_RUN && mcu3.injected == 2, "injects are sent once, not repeated on later frames");

        Bytes bad_hb = HB;
        bad_hb[bad_hb.size() - 1] = (char)((u8)bad_hb[bad_hb.size() - 1] ^ 0xFF);
        Slave mcu4;
        mcu4.add_inject(bad_hb);
        mcu4.react_stream(build_frame(CMD_QUERY_STATE));
        ck(endswith(mcu4.react_stream(HB), bad_hb), "a deliberately corrupt inject is passed through byte for byte");

        Slave mcu5;
        std::vector<Bytes> r5 = mcu5.react(Frame(0, CMD_HEARTBEAT, Bytes()));
        ck(r5.size() == 1 && r5[0] == ACK_BOOT, "a slave with no injects behaves exactly as before");

        /* One bad header used to leave the MCU waiting for 64 KB before it answered again. */
        Slave mcu6;
        Bytes silent = mcu6.react_stream(H("55aa0000ffff"));
        Bytes answers;
        for (int i = 0; i < 3; i++)
            answers += mcu6.react_stream(HB); /* a statement each: the first answer differs */
        ck(silent.empty() && answers == ACK_BOOT + ACK_RUN + ACK_RUN && mcu6.heartbeats == 3,
           "the simulated MCU goes on answering heartbeats after a bad header");
    }

    printf("\nAll %d TuyaMCU self-tests passed.\n", g_checks);
    return g_checks;
}

} /* namespace tuyamcu */
