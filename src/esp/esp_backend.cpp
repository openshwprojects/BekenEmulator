#include "emulator_backend.h"
#include "esp/esp_machine.h"
#include "esp/esp_wifi_receiver.h"
#include "esp/esp_ble_hci.h"
#include "esp/esp_symbols.h"
#include "json.h"
#include "netstack.h"
#include "wifipeer.h"
#include "tuyamcu.h"
#include "platform.h"
#include <set>
#include <algorithm>
#include <exception>

namespace {
/* Two hex digits at text[at]; false if either is not a hex digit. */
bool hex_byte(const std::string &text, size_t at, long long &value) {
    if (at + 1 >= text.size()) return false;
    int v = 0;
    for (size_t i = at; i < at + 2; ++i) {
        const char c = text[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return false;
    }
    value = v;
    return true;
}

/* EMU_MAX_INSNS: unset, empty or 0 is no limit (the sample runners pass 0 for that).
 * Any other text has to be an instruction count: one that is not must fail the run
 * instead of quietly turning a run its caller meant to bound into an endless one. */
bool instruction_limit(u64 &limit, std::string &error) {
    const std::string text = env_get("EMU_MAX_INSNS");
    long long configured = 0;
    limit = 0;
    if (text.empty()) return true;
    if (!parse_int(text, 0, configured) || configured < 0) {
        error = "EMU_MAX_INSNS must be an instruction count (0 for no limit), not \"" + text + "\"";
        return false;
    }
    limit = (u64)configured;
    return true;
}

class EspBackend : public EmulatorBackend {
    struct AirBridge : public Esp8266WifiDma::Air {
        EspBackend *owner;
        AirBridge() : owner(0) {}
        bool transmit(const Esp8266WifiDma::Frame &frame) {
            if (!owner || (!owner->wifi_peer_ && owner->extra_aps_.empty())) return false;
            owner->wifi_receiver_->transmitted(frame);
            bool acked = false;
            if (owner->wifi_peer_) {
                owner->wifi_peer_->on_device_tx(frame.bytes);
                acked = owner->wifi_peer_->acknowledges(frame.bytes);
            }
            for (size_t i = 0; i < owner->extra_aps_.size(); ++i) {
                owner->extra_aps_[i]->on_device_tx(frame.bytes);
                acked = owner->extra_aps_[i]->acknowledges(frame.bytes) || acked;
            }
            return acked;
        }
    };
    struct AdcUpdate {
        int channel, value;
        bool millivolts;
        AdcUpdate(int ch, int val, bool mv) : channel(ch), value(val), millivolts(mv) {}
    };
    EspMachine machine_;
    EspWifiReceiver *wifi_receiver_;
    BackendInfo info_;
    BuildOptions options_;
    volatile long stopping_, paused_;
    mutable Mutex control_;
    BackendStatus published_;
    Bytes pending_uart_[3];
    std::vector<std::pair<int, int> > pending_gpio_;
    std::vector<AdcUpdate> pending_adc_;
    XtensaResult result_;
    /* Why this run failed when the guest is not to blame: a bad EMU_MAX_INSNS, a state
     * file that could not be written, an internal error. Reported like a guest fault. */
    std::string run_error_;
    std::set<u32> trace_;
    size_t sent_[3];
    void (*sink_)(void *, int, u8);
    void *sink_context_;
    void (*net_sink_)(void *, const std::string &);
    void *net_sink_context_;
    void (*frame_sink_)(void *, const std::string &, const Bytes &, u64);
    void *frame_sink_context_;
    AirBridge air_;
    WifiPeer *wifi_peer_;
    std::vector<WifiPeer *> extra_aps_; /* --wifi-ap */
    netstack::EthPcap *ip_pcap_;
    tuyamcu::Slave *tuyamcu_;
    bool uart_at_line_start_;
    std::string wifi_receive_error_;
    /* --uart-tcp: one listener per bridged port (0..2 UART, 3 USB). */
    struct SerialBridge {
        int port, tcp_port;
        sock_t listener, client;
        size_t sent;
        Bytes pending;
        SerialBridge(int p, int t) : port(p), tcp_port(t), listener(BK_BAD_SOCK), client(BK_BAD_SOCK), sent(0) {}
    };
    std::vector<SerialBridge> bridges_;
    double wall_origin_;
    u64 guest_origin_us_;
    unsigned efuse_generation_;
    std::map<u32, u64> pc_samples_;
    u64 next_pc_sample_;

    void report_pc_profile() {
        if (pc_samples_.empty()) return;
        /* Firmware functions from --elf (its entries for mask ROM addresses are
         * aliases), mask ROM functions from the ROM ELF itself. */
        std::vector<ElfFunction> table, part;
        Bytes elf;
        if (!options_.elf_path.empty() && read_file(options_.elf_path, elf) && read_elf_functions(elf, part))
            for (size_t i = 0; i < part.size(); ++i)
                if (part[i].address < 0x40000000u || part[i].address >= 0x40060000u) table.push_back(part[i]);
        if (!options_.rom_path.empty() && read_file(options_.rom_path, elf) && read_elf_functions(elf, part))
            for (size_t i = 0; i < part.size(); ++i)
                if (part[i].address >= 0x40000000u && part[i].address < 0x40060000u) table.push_back(part[i]);
        std::sort(table.begin(), table.end());
        std::map<std::string, u64> by_name;
        u64 total = 0;
        for (std::map<u32, u64>::const_iterator i = pc_samples_.begin(); i != pc_samples_.end(); ++i) {
            total += i->second;
            std::string name = function_at(table, i->first);
            if (name.empty()) /* no symbol holds it: 64-byte blocks keep a loop together */
                name = strf("0x%08x%s", i->first & ~0x3fu,
                            i->first >= 0x40000000u && i->first < 0x40060000u ? " (mask ROM)" : "");
            by_name[name] += i->second;
        }
        std::vector<std::pair<u64, std::string> > top;
        for (std::map<std::string, u64>::const_iterator i = by_name.begin(); i != by_name.end(); ++i)
            top.push_back(std::make_pair(i->second, i->first));
        std::sort(top.rbegin(), top.rend());
        out_write(strf("[PROFILE] %llu samples, one per %llu instructions\n",
            (unsigned long long)total, (unsigned long long)options_.pc_profile));
        for (size_t i = 0; i < top.size() && i < 25; ++i)
            out_write(strf("[PROFILE] %5.1f%% %8llu %s\n", 100.0 * top[i].first / total,
                (unsigned long long)top[i].first, top[i].second.c_str()));
    }

    void report_efuse() {
        if (machine_.efuse_generation() == efuse_generation_) return;
        efuse_generation_ = machine_.efuse_generation();
        net_log("[EFUSE] " + machine_.efuse_summary());
    }
    void fail_run(const std::string &message) {
        if (run_error_.empty()) run_error_ = message;
        else run_error_ += "; " + message;
    }
    /* write_file takes the path as UTF-8 on every host and reports a short write. */
    void save_state() {
        if (!options_.efuse_path.empty() && !write_file(options_.efuse_path, machine_.efuse_image()))
            fail_run("--efuse could not write " + options_.efuse_path);
        if (!options_.flash_save_path.empty() && !write_file(options_.flash_save_path, machine_.flash()))
            fail_run("--flash-save could not write " + options_.flash_save_path);
    }
    /* How many instructions the guest retires in a millisecond at its current clock. */
    u64 instructions_per_ms() const {
        const u64 rate = (u64)machine_.cpu_frequency_mhz() * 1000u / machine_.instruction_cycles();
        return rate ? rate : 1;
    }
    /* Bytes from the host for a serial port arrive paced like a wire, at the port's own
     * baud rate: pushed in at once, whatever exceeds the 128-byte receive FIFO is lost.
     * ESP32-S3 console input also goes to the USB Serial/JTAG port, once - the firmware
     * reads whichever of the two its console is on. */
    void serial_input(unsigned port, const Bytes &data) {
        machine_.receive_uart_line(port, data);
        if (port == 0 && machine_.chip() == esp::CHIP_ESP32S3) machine_.receive_usb_serial(data);
    }

    const std::string &bridge_output(int port) const {
        return port == 3 ? machine_.usb_serial_tx() : machine_.uart_output((unsigned)port);
    }
    bool bridged(int port) const {
        for (size_t i = 0; i < bridges_.size(); ++i)
            if (bridges_[i].port == port) return true;
        return false;
    }
    bool open_bridges(std::string *err) {
        if (bridges_.empty()) return true;
        net_init();
        for (size_t i = 0; i < bridges_.size(); ++i) {
            SerialBridge &b = bridges_[i];
            if (b.port == 3 && machine_.chip() != esp::CHIP_ESP32S3) {
                if (err) *err = "--uart-tcp usb needs the ESP32-S3 USB Serial/JTAG port.";
                return false;
            }
            if (b.port == 2 && machine_.chip() == esp::CHIP_ESP8266) {
                if (err) *err = "ESP8266 has UART 0 and 1 only.";
                return false;
            }
            std::string e;
            b.listener = tcp_listen("127.0.0.1", b.tcp_port, &e);
            if (b.listener == BK_BAD_SOCK) {
                if (err) *err = strf("--uart-tcp cannot listen on 127.0.0.1:%d: %s", b.tcp_port, e.c_str());
                return false;
            }
            if (!options_.only_uart)
                out_write(strf("[UART] %s bridged to 127.0.0.1:%d\n",
                    b.port == 3 ? "USB Serial/JTAG" : strf("UART%d", b.port).c_str(), b.tcp_port));
        }
        return true;
    }
    void close_bridges() {
        for (size_t i = 0; i < bridges_.size(); ++i) {
            if (bridges_[i].client != BK_BAD_SOCK) sock_close(bridges_[i].client);
            if (bridges_[i].listener != BK_BAD_SOCK) sock_close(bridges_[i].listener);
            bridges_[i].client = bridges_[i].listener = BK_BAD_SOCK;
        }
    }
    void poll_bridges() {
        for (size_t i = 0; i < bridges_.size(); ++i) {
            SerialBridge &b = bridges_[i];
            const std::string &out = bridge_output(b.port);
            if (b.client == BK_BAD_SOCK) {
                sock_t c = tcp_accept(b.listener);
                if (c == BK_BAD_SOCK) { b.sent = out.size(); continue; }
                sock_set_nonblocking(c);
                b.client = c;
                b.sent = out.size(); /* a client sees what is sent after it connects */
                b.pending.clear();
            }
            char buf[1024];
            for (;;) {
                const int n = sock_recv(b.client, buf, sizeof(buf));
                if (n > 0) {
                    const Bytes data(buf, (size_t)n);
                    if (b.port == 3) machine_.receive_usb_serial(data);
                    else machine_.receive_uart_line((unsigned)b.port, data);
                    continue;
                }
                if (n == 0 || n == -2) {
                    sock_close(b.client);
                    b.client = BK_BAD_SOCK;
                }
                break;
            }
            if (b.client == BK_BAD_SOCK) continue;
            if (out.size() > b.sent) {
                b.pending += out.substr(b.sent);
                b.sent = out.size();
            }
            while (!b.pending.empty()) {
                const int n = sock_send(b.client, b.pending.data(), (int)b.pending.size());
                if (n > 0) { b.pending.erase(0, (size_t)n); continue; }
                if (n == -2) { sock_close(b.client); b.client = BK_BAD_SOCK; }
                break;
            }
        }
    }
    /* --elf + VHCI symbols: the controller model; --ble-central: its peer. */
    EspBleHci *ble_hci_;
    sock_t central_listener_, central_client_;
    std::string central_in_;
    Bytes central_out_;

    void central_send(const std::string &line) {
        if (central_client_ == BK_BAD_SOCK) return;
        central_out_ += line + "\n";
    }
    void central_request(const std::string &line) {
        JsonValue request;
        std::string error;
        if (!json_parse(line, request) || !request.is_obj() || !request.get("op").is_str()) {
            central_send("{\"ev\":\"error\",\"error\":\"bad request\"}");
            return;
        }
        const std::string op = request.get("op").as_str();
        bool ok = true;
        if (op == "connect") {
            Bytes peer;
            if (request.get("address").is_str()) {
                const std::string &text = request.get("address").as_str();
                for (size_t i = 0; i + 1 < text.size() && peer.size() < 6; i += 3) {
                    long long v = 0;
                    if (!hex_byte(text, i, v)) break;
                    peer += (char)v;
                }
            }
            ok = ble_hci_->connect(peer, error);
        } else if (op == "disconnect") {
            const long long reason = request.get("reason").is_int() ? request.get("reason").as_int() : 0x13;
            ok = ble_hci_->disconnect((u8)reason, error);
        } else if (op == "l2cap") {
            const std::string &text = request.get("data").as_str();
            Bytes payload;
            for (size_t i = 0; i + 1 < text.size(); i += 2) {
                long long v = 0;
                if (!hex_byte(text, i, v)) { ok = false; error = "bad hex data"; break; }
                payload += (char)v;
            }
            if (ok) ok = ble_hci_->send_l2cap((u16)request.get("cid").as_int(), payload, error);
        } else if (op == "state") {
            central_send(strf("{\"ev\":\"state\",\"controller\":%u,\"advertising\":%s,\"connected\":%s}",
                machine_.bt_controller_status(), ble_hci_->advertising() ? "true" : "false",
                ble_hci_->connected() ? "true" : "false"));
        } else {
            ok = false;
            error = "unknown op " + op;
        }
        if (!ok) central_send("{\"ev\":\"error\",\"op\":\"" + op + "\",\"error\":\"" + error + "\"}");
    }
    void poll_ble() {
        while (!ble_hci_->log.empty()) {
            net_log(ble_hci_->log.front());
            ble_hci_->log.pop_front();
        }
        if (central_listener_ == BK_BAD_SOCK) { ble_hci_->peer_events.clear(); return; }
        if (central_client_ == BK_BAD_SOCK) {
            sock_t c = tcp_accept(central_listener_);
            if (c != BK_BAD_SOCK) {
                sock_set_nonblocking(c);
                central_client_ = c;
                central_in_.clear();
                central_out_.clear();
                ble_hci_->peer_events.clear();
                central_request("{\"op\":\"state\"}");
                central_send(ble_hci_->advert_json());
            } else {
                ble_hci_->peer_events.clear();
                return;
            }
        }
        while (!ble_hci_->peer_events.empty()) {
            central_send(ble_hci_->peer_events.front());
            ble_hci_->peer_events.pop_front();
        }
        char buf[2048];
        for (;;) {
            const int n = sock_recv(central_client_, buf, sizeof(buf));
            if (n > 0) { central_in_.append(buf, (size_t)n); continue; }
            if (n == 0 || n == -2) {
                sock_close(central_client_);
                central_client_ = BK_BAD_SOCK;
                std::string ignored;
                if (ble_hci_->connected()) ble_hci_->disconnect(0x13, ignored);
                return;
            }
            break;
        }
        size_t end;
        while ((end = central_in_.find('\n')) != std::string::npos) {
            const std::string line = strip(central_in_.substr(0, end));
            central_in_.erase(0, end + 1);
            if (!line.empty()) central_request(line);
        }
        while (!central_out_.empty()) {
            const int n = sock_send(central_client_, central_out_.data(), (int)central_out_.size());
            if (n > 0) { central_out_.erase(0, (size_t)n); continue; }
            if (n == -2) { sock_close(central_client_); central_client_ = BK_BAD_SOCK; }
            break;
        }
    }
    void tick_wifi(u64 insns) {
        if (wifi_peer_) wifi_peer_->tick(insns);
        for (size_t i = 0; i < extra_aps_.size(); ++i) extra_aps_[i]->tick(insns);
    }
    /* --realtime: hold the guest while its clock is ahead of the host's. */
    void pace_to_host() {
        for (;;) {
            const double guest_us = double(machine_.elapsed_us() - guest_origin_us_);
            const double host_us = (mono_time() - wall_origin_) * 1e6;
            if (guest_us <= host_us + 2000.0 || atomic_get(&stopping_)) return;
            if (!bridges_.empty()) poll_bridges();
            if (ble_hci_) poll_ble();
            apply_inputs();
            tick_wifi(machine_.instructions());
            sleep_ms(1);
        }
    }

    void net_log(const std::string &msg) {
        if (net_sink_) {
            net_sink_(net_sink_context_, msg);
            return;
        }
        Bytes data = Bytes(msg) + "\n";
        if (sink_) {
            Bytes all = Bytes("\n") + data;
            for (size_t i = 0; i < all.size(); ++i)
                sink_(sink_context_, 0, (u8)all[i]);
            return;
        }
        if (!uart_at_line_start_) {
            data = Bytes("\n") + data;
            uart_at_line_start_ = true;
        }
        out_write(data);
        out_flush();
    }
    static void wifi_inject(void *ctx, const Bytes &frame, int) {
        EspBackend *b = (EspBackend *)ctx;
        Esp8266WifiDma::RxInfo info;
        info.rate = 11;
        info.channel = b->wifi_peer_ ? b->wifi_peer_->channel()
                     : (!b->extra_aps_.empty() ? b->extra_aps_[0]->channel() : 1);
        info.rssi_dbm = -40;
        std::string error;
        b->wifi_receiver_->enqueue(frame,info,&error);
    }
    static void wifi_net_log(void *ctx, const std::string &msg) {
        ((EspBackend *)ctx)->net_log(msg);
    }
    static u64 wifi_now_us(void *ctx) {
        return ((EspBackend *)ctx)->machine_.elapsed_us();
    }
    static void wifi_on_frame(void *ctx, const std::string &dir, const Bytes &frame, u64 now_us) {
        EspBackend *b = (EspBackend *)ctx;
        if (b->ip_pcap_) b->ip_pcap_->write(frame, now_us);
        if (b->frame_sink_) b->frame_sink_(b->frame_sink_context_, dir, frame, now_us);
    }

    void publish_status() {
        BackendStatus out;
        out.pc = machine_.cpu(machine_.active_core()).pc();
        out.instructions = machine_.instructions();
        out.elapsed_us = machine_.elapsed_us();
        out.elapsed_us_known = true;
        out.reset_count = machine_.reset_count();
        out.forward_listening = wifi_peer_ && wifi_peer_->net && wifi_peer_->net->listener_count() > 0;
        out.faulted = result_ != XTENSA_OK && result_ != XTENSA_WAIT;
        out.diagnostic = machine_.diagnostic();
        out.pwm_summary = machine_.pwm_summary();
        if (out.faulted && out.diagnostic.empty())
            out.diagnostic = strf("%s execution stopped (result %d) at PC 0x%08x, instruction 0x%06x",
                info_.chip.c_str(), (int)result_, out.pc, machine_.cpu(machine_.active_core()).last_instruction());
        if (!run_error_.empty()) {
            out.diagnostic = out.faulted ? out.diagnostic + "; " + run_error_ : run_error_;
            out.faulted = true;
        }
        for (unsigned pin = 0; pin < info_.gpio_pins; ++pin) {
            BackendStatus::Gpio state;
            if (machine_.gpio_state(pin, state.input, state.output, state.enabled, &state.pullup))
                out.gpio[(int)pin] = state;
        }
        ScopedLock lock(control_);
        published_ = out;
    }
    void apply_inputs() {
        ScopedLock lock(control_);
        for (unsigned port = 0; port < 3; ++port) {
            if (!pending_uart_[port].empty()) {
                serial_input(port, pending_uart_[port]);
                pending_uart_[port].clear();
            }
        }
        for (std::vector<std::pair<int, int> >::const_iterator i = pending_gpio_.begin(); i != pending_gpio_.end(); ++i)
            machine_.set_gpio_input(i->first, i->second);
        pending_gpio_.clear();
        for (std::vector<AdcUpdate>::const_iterator i = pending_adc_.begin(); i != pending_adc_.end(); ++i) {
            if (i->millivolts)
                machine_.set_adc_voltage(i->channel / 16 + 1, i->channel % 16, i->value);
            else
                machine_.set_adc_input(i->channel / 16 + 1, i->channel % 16, i->value);
        }
        pending_adc_.clear();
    }

    void flush_uart() {
        for (unsigned port = 0; port < 3; ++port) {
            const std::string &bytes = machine_.uart(port);
            if (bytes.size() <= sent_[port]) continue;
            if (port != 0 && bridged((int)port)) { sent_[port] = bytes.size(); continue; }
            Bytes chunk = bytes.substr(sent_[port]);
            if (port == 0 && tuyamcu_) {
                Bytes reply = tuyamcu_->react_stream(chunk);
                /* The MCU is a UART peer: its answer comes back over the wire, at its pace. */
                if (!reply.empty()) machine_.receive_uart_line(0, reply);
            }
            if (sink_) {
                for (; sent_[port] < bytes.size(); ++sent_[port])
                    sink_(sink_context_, (int)port, (u8)bytes[sent_[port]]);
            } else {
                out_write(chunk);
                uart_at_line_start_ = (u8)chunk[chunk.size() - 1] == 0x0A;
                if (uart_at_line_start_) out_flush();
                sent_[port] = bytes.size();
            }
        }
    }
public:
    explicit EspBackend(const BuildOptions &options)
        : machine_(options.chip == "ESP32-S3" ? esp::CHIP_ESP32S3 :
                   (options.chip == "ESP32" ? esp::CHIP_ESP32 : esp::CHIP_ESP8266)),
          wifi_receiver_(0),
          options_(options), stopping_(0), paused_(0), result_(XTENSA_OK), sink_(0), sink_context_(0),
          net_sink_(0), net_sink_context_(0), frame_sink_(0), frame_sink_context_(0),
          wifi_peer_(0), ip_pcap_(0), tuyamcu_(0), uart_at_line_start_(true),
          wall_origin_(0), guest_origin_us_(0), efuse_generation_(0), next_pc_sample_(0), ble_hci_(0),
          central_listener_(BK_BAD_SOCK),
          central_client_(BK_BAD_SOCK) {
        backend_info(options.chip, info_);
        for (size_t i = 0; i < options.uart_tcp.size(); ++i)
            bridges_.push_back(SerialBridge(options.uart_tcp[i].first, options.uart_tcp[i].second));
        sent_[0] = sent_[1] = sent_[2] = 0;
        air_.owner = this;
    }
    ~EspBackend() {
        for (size_t i = 0; i < extra_aps_.size(); ++i) {
            extra_aps_[i]->close();
            delete extra_aps_[i]; /* the peer owns its IP stack */
        }
        extra_aps_.clear();
        if (central_client_ != BK_BAD_SOCK) sock_close(central_client_);
        if (central_listener_ != BK_BAD_SOCK) sock_close(central_listener_);
        delete ble_hci_;
        close_bridges();
        close_network();
        delete wifi_receiver_;
        delete tuyamcu_;
    }
    bool load(const Bytes &bytes, const esp::FlashImage &layout, std::string *err) {
        if (options_.rom_hle && options_.rom_path.empty()) {
            if (err) *err = "--rom-hle requires --rom with a silicon ROM image.";
            return false;
        }
        if (options_.psram_mb > 8 || !machine_.set_psram_size(options_.psram_mb*0x100000)) {
            if (err) *err = "External PSRAM requires ESP32 or ESP32-S3 and a size of 0, 2, 4 or 8 MiB.";
            return false;
        }
        if (options_.xtal_mhz && !machine_.set_xtal_frequency(options_.xtal_mhz)) {
            if (err) *err = "Invalid crystal frequency for " + info_.chip + ".";
            return false;
        }
        if (!options_.efuse_path.empty() && machine_.chip() != esp::CHIP_ESP32S3) {
            if (err) *err = "--efuse is implemented for the ESP32-S3.";
            return false;
        }
        if (options_.rom_boot ? !machine_.power_on_from_rom(bytes, err)
                              : !machine_.load(bytes, layout, options_.with_boot, err)) return false;
        if (!options_.efuse_path.empty()) {
            Bytes image;
            if (read_file(options_.efuse_path, image) && !machine_.set_efuse_image(image)) {
                if (err) *err = "--efuse " + options_.efuse_path + " is not a 352-byte ESP32-S3 eFuse image.";
                return false;
            }
            if (!options_.only_uart && !image.empty())
                out_write("[EFUSE] " + machine_.efuse_summary() + "\n");
        }
        efuse_generation_ = machine_.efuse_generation();
        if (options_.insn_cycles && !machine_.set_instruction_cycles(options_.insn_cycles)) {
            if (err) *err = "--insn-cycles must be between 1 and 256.";
            return false;
        }
        if (!open_bridges(err)) return false;
        for (size_t i = 0; i < options_.wifi_aps.size(); ++i) {
            if (!wifi_receiver_) wifi_receiver_ = new EspWifiReceiver(machine_);
            machine_.set_wifi_air(&air_);
            netstack::NetConfig cfg;
            cfg.mac = Bytes("\x02\x00\x00\x00\x01", 5) + (char)(i + 1);
            cfg.gateway = true;
            cfg.ip = Bytes("\xc0\xa8", 2) + (char)(2 + i) + Bytes("\x01", 1);
            cfg.net_out = options_.wifi_ap_net_out;
            netstack::NetStack *net = new netstack::NetStack(cfg, &EspBackend::wifi_net_log, this);
            net->on_frame = &EspBackend::wifi_on_frame;
            net->on_frame_ctx = this;
            WifiPeer *ap = new WifiPeer(cfg.mac, net, &EspBackend::wifi_inject, this,
                                        &EspBackend::wifi_net_log, this, "ap", options_.wifi_aps[i].first,
                                        options_.wifi_ap_channel, "", &EspBackend::wifi_now_us, this,
                                        0, options_.wifi_aps[i].second);
            ap->set_air_encryption(true);
            extra_aps_.push_back(ap);
        }
        if (!options_.elf_path.empty()) {
            Bytes elf;
            std::string e;
            if (!read_file(options_.elf_path, elf) || !machine_.load_symbols(elf, &e)) {
                if (err) *err = "Cannot read symbols from --elf " + options_.elf_path + (e.empty() ? "" : ": " + e);
                return false;
            }
            u32 address;
            if (machine_.symbol("esp_vhci_host_send_packet", address)) {
                ble_hci_ = new EspBleHci();
                if (!machine_.attach_ble_hci(ble_hci_, &e)) {
                    if (err) *err = "Bluetooth controller model: " + e;
                    return false;
                }
                if (!options_.only_uart) out_write("[BLE] HCI controller model replaces the controller library\n");
            } else if (options_.ble_central_port) {
                if (err) *err = "--ble-central: the firmware ELF has no VHCI controller API (esp_vhci_host_send_packet).";
                return false;
            }
        }
        if (options_.ble_central_port && ble_hci_) {
            net_init();
            std::string e;
            central_listener_ = tcp_listen("127.0.0.1", options_.ble_central_port, &e);
            if (central_listener_ == BK_BAD_SOCK) {
                if (err) *err = strf("--ble-central cannot listen on 127.0.0.1:%d: %s", options_.ble_central_port, e.c_str());
                return false;
            }
            if (!options_.only_uart) out_write(strf("[BLE] virtual central on 127.0.0.1:%d\n", options_.ble_central_port));
        }
        for(std::map<int,int>::const_iterator i=options_.adc_inputs.begin();i!=options_.adc_inputs.end();++i) {
            if(i->first<0 || !machine_.set_adc_input(i->first/16+1,i->first%16,i->second)) {
                if(err)*err=strf("Invalid %s ADC channel %d or raw value %d.",info_.chip.c_str(),i->first,i->second);
                return false;
            }
        }
        for(std::map<int,int>::const_iterator i=options_.adc_voltage_inputs.begin();i!=options_.adc_voltage_inputs.end();++i) {
            if(i->first<0 || !machine_.set_adc_voltage(i->first/16+1,i->first%16,i->second)) {
                if(err)*err=strf("Invalid %s ADC channel %d or voltage %d mV.",info_.chip.c_str(),i->first,i->second);
                return false;
            }
        }
        if (options_.wifi) machine_.set_wifi_air(&air_);
        if (options_.tuyamcu || !options_.tuyamcu_dps.empty() || !options_.tuyamcu_injects.empty()) {
            std::string pid = options_.tuyamcu_pid.empty() ? "bekenemulator000" : options_.tuyamcu_pid;
            tuyamcu_ = new tuyamcu::Slave(pid, "1.0.0", options_.tuyamcu_raw);
            for (size_t i = 0; i < options_.tuyamcu_dps.size(); ++i)
                tuyamcu_->set_dp(options_.tuyamcu_dps[i].first, options_.tuyamcu_dps[i].second.type,
                                 options_.tuyamcu_dps[i].second.ivalue, options_.tuyamcu_dps[i].second.svalue);
            for (size_t i = 0; i < options_.tuyamcu_injects.size(); ++i)
                tuyamcu_->add_inject(options_.tuyamcu_injects[i]);
        }
        if (!options_.rom_path.empty()) {
            Bytes rom;
            if (!read_file(options_.rom_path, rom)) {
                if (err) *err = "Cannot read the supplied silicon ROM image.";
                return false;
            }
            if (!machine_.load_rom(rom, err)) return false;
        }
        machine_.set_rom_hle(options_.rom_hle);
        for (std::map<int, int>::const_iterator i = options_.gpio_inputs.begin(); i != options_.gpio_inputs.end(); ++i) {
            if (!machine_.set_gpio_input(i->first, i->second)) {
                if (err) *err = strf("Invalid %s GPIO input pin %d or level %d.",
                    info_.chip.c_str(), i->first, i->second);
                return false;
            }
        }
        publish_status();
        return true;
    }
    const BackendInfo &info() const { return info_; }
    bool setup(std::string *) { return true; }
    /* The run loop: step the machine and serve the host side until the guest faults, a
     * stop is requested or `limit` instructions (0: no limit) are spent. Returns whether
     * the limit ran out on halted time rather than on executed instructions. */
    bool execute(bool wait_for_input, u64 limit) {
        /* Host time the guest spent halted in WAITI with no event scheduled, counted as the
         * instructions it would have retired meanwhile. It is spent against EMU_MAX_INSNS
         * and --uart1-rx-delay like executed instructions, so a guest that halts for good
         * still ends a bounded run and still gets its queued input. The instruction count
         * the run reports stays the executed one. */
        u64 idle_instructions = 0;
        bool limit_hit_idle = false;
        bool fed = options_.uart1_rx.empty();
        u64 delay = options_.uart1_rx_delay_set ? options_.uart1_rx_delay : CONSOLE_RX_HOLDOFF_INSNS;
        bool paused = false;
        unsigned control_iterations = 0;
        for (;;) {
            const u64 instructions = machine_.instructions();
            const u64 spent = instructions + idle_instructions;
            if (limit && spent >= limit) {
                limit_hit_idle = instructions < limit;
                break;
            }
            const bool service_inputs = (instructions & 1023) == 0 || result_ == XTENSA_WAIT;
            if ((control_iterations++ & 1023) == 0 || service_inputs || paused) {
                if (atomic_get(&stopping_)) break;
                paused = atomic_get(&paused_) != 0;
            }
            if (service_inputs || paused) {
                apply_inputs();
                if ((instructions & 16383) == 0 || result_ == XTENSA_WAIT || paused) publish_status();
            }
            if (paused) {
                sleep_ms(2);
                continue;
            }
            if (!fed && spent >= delay) {
                serial_input(0, options_.uart1_rx);
                fed = true;
            }
            if (options_.pc_profile && instructions >= next_pc_sample_) {
                ++pc_samples_[machine_.cpu(machine_.active_core()).pc()];
                next_pc_sample_ = instructions + options_.pc_profile;
            }
            if (!trace_.empty()) {
                u32 pc = machine_.cpu(machine_.active_core()).pc();
                if (trace_.erase(pc))
                    out_write(strf("[EMU_PC] 0x%08x\n", pc));
            }
            result_ = machine_.step();
            const u64 executed = machine_.instructions();
            if ((executed & 1023) == 0 || result_ != XTENSA_OK) {
                flush_uart();
                machine_.wake_peripherals(); /* inputs may have queued an earlier event */
                if (!bridges_.empty()) poll_bridges();
                if (ble_hci_) poll_ble();
                report_efuse();
                if (options_.realtime) pace_to_host();
                tick_wifi(executed);
                if(wifi_receiver_ && !wifi_receiver_->error().empty() && wifi_receive_error_!=wifi_receiver_->error()) {
                    wifi_receive_error_=wifi_receiver_->error();
                    net_log("[WIFI] RX rejected: "+wifi_receive_error_);
                }
            }
            if (result_ == XTENSA_WAIT && wait_for_input) {
                const double halted = mono_time();
                sleep_ms(1);
                idle_instructions += (u64)((mono_time() - halted) * 1000.0 * (double)instructions_per_ms()) + 1;
            } else if (result_ != XTENSA_OK) break;
        }
        tick_wifi(machine_.instructions());
        return limit_hit_idle;
    }
    void run(bool wait_for_input) {
        u64 limit = 0;
        run_error_.clear();
        if (!instruction_limit(limit, run_error_)) {
            publish_status();
            out_write("\n[!] " + run_error_ + "\n");
            out_flush();
            return;
        }
        if (!options_.only_uart)
            out_write(strf("Starting %s (%s) at 0x%08x...\n", info_.chip.c_str(),
                info_.architecture.c_str(), machine_.cpu().pc()));
        wall_origin_ = mono_time();
        guest_origin_us_ = machine_.elapsed_us();
        bool limit_hit_idle = false;
        try {
            limit_hit_idle = execute(wait_for_input, limit);
        } catch (const std::exception &e) {
            /* Nothing in the loop is meant to throw. If something does, end the run with a
             * diagnosis instead of taking the process - or the desktop UI - down with it. */
            fail_run(std::string("internal error: ") + e.what());
        }
        flush_uart();
        if (!bridges_.empty()) poll_bridges();
        report_efuse();
        save_state();
        report_pc_profile();
        publish_status();
        BackendStatus current = status();
        if (current.faulted)
            out_write("\n[!] " + current.diagnostic + "\n");
        if (limit_hit_idle && !options_.only_uart)
            out_write("[EMU] EMU_MAX_INSNS ran out while the guest was halted in WAITI with no event scheduled\n");
        if (env_has("EMU_REPORT"))
            out_write(strf("[EMU_INSNS] %llu\n", (unsigned long long)current.instructions));
        /* EMU_DUMP_MMIO=0x60004558,0x6000455c: these registers' values at the end of the run, one
           "[MMIO] address = value" line each - e.g. which signal the firmware routed to a pad. */
        {
            const std::string list = env_get("EMU_DUMP_MMIO");
            size_t at = 0;
            while (at < list.size()) {
                size_t comma = list.find(',', at);
                if (comma == std::string::npos) comma = list.size();
                const std::string item = list.substr(at, comma - at);
                char *end = 0;
                const unsigned long address = strtoul(item.c_str(), &end, 16);
                u32 value = 0;
                if (end != item.c_str() && machine_.read((u32)address, 4, value, false))
                    out_write(strf("[MMIO] 0x%08lx = 0x%08x\n", address, (unsigned)value));
                else if (!item.empty())
                    out_write(strf("[MMIO] %s unreadable\n", item.c_str()));
                at = comma + 1;
            }
        }
        if (!options_.only_uart)
            out_write(strf("Emulation finished. PC: 0x%08x, instructions: %llu\n", current.pc,
                (unsigned long long)current.instructions));
        out_flush();
    }
    void stop() { atomic_set(&stopping_, 1); }
    void pause(bool paused) { atomic_set(&paused_, paused ? 1 : 0); }
    bool is_paused() const { return atomic_get(const_cast<volatile long *>(&paused_)) != 0; }
    BackendStatus status() const {
        ScopedLock lock(control_);
        return published_;
    }
    void trace_pc(u32 address) { trace_.insert(address); }
    void set_uart_sink(void (*sink)(void *, int, u8), void *ctx) {
        sink_ = sink;
        sink_context_ = ctx;
    }
    void set_net_sink(void (*sink)(void *, const std::string &), void *ctx) {
        net_sink_ = sink;
        net_sink_context_ = ctx;
    }
    void set_frame_sink(void (*sink)(void *, const std::string &, const Bytes &, u64), void *ctx) {
        frame_sink_ = sink;
        frame_sink_context_ = ctx;
    }
    bool feed_uart(unsigned port, const Bytes &bytes) {
        if (port >= 3 || !(info_.uart_rx_mask & (1u << port))) return false;
        ScopedLock lock(control_);
        pending_uart_[port] += bytes;
        return true;
    }
    bool set_gpio_input(int pin, int level) {
        if (pin < 0 || (unsigned)pin >= info_.gpio_pins
            || level < -1 || level > 1) return false;
        ScopedLock lock(control_);
        if(!published_.gpio.count(pin))return false;
        pending_gpio_.push_back(std::make_pair(pin, level));
        return true;
    }
    bool set_adc_input(int channel, int value, bool millivolts) {
        if (channel < 0) return false;
        if (info_.chip == "ESP32" || info_.chip == "ESP32-S3") {
            const int max_adc1 = info_.chip == "ESP32-S3" ? 9 : 7;
            const bool valid_ch = (channel <= max_adc1) || (channel >= 16 && channel <= 25);
            const int max_val = millivolts ? 3300 : 4095;
            if (!valid_ch || value < 0 || value > max_val) return false;
        } else {
            const int max_val = millivolts ? 1000 : 1023;
            if (channel != 0 || value < 0 || value > max_val) return false;
        }
        ScopedLock lock(control_);
        pending_adc_.push_back(AdcUpdate(channel, value, millivolts));
        return true;
    }
    void attach_wifi_peer(const std::string &role, const std::string &ssid, int channel,
                          const Bytes &peer_mac, const std::string &passphrase,
                          const std::vector<std::pair<int, int> > &forwards, bool net_out,
                          const std::string &pcap, const StrList &http_gets,
                          const std::vector<std::pair<std::string, Bytes> > &mqtt_pubs,
                          const std::vector<Bytes> &tls_psks, bool tuya_legacy_identity_psk) {
        close_network();
        if(!wifi_receiver_)wifi_receiver_=new EspWifiReceiver(machine_);
        machine_.set_wifi_air(&air_);
        Bytes mac = peer_mac.empty() ? Bytes("\x02\x00\x00\x00\x00\x01", 6) : peer_mac;
        netstack::NetConfig cfg;
        cfg.mac = mac;
        cfg.gateway = (role == "ap");
        cfg.ip = (role == "ap") ? netstack::str2ip("192.168.1.1") : Bytes();
        cfg.net_out = net_out;
        cfg.forwards = forwards;
        cfg.http_gets = http_gets;
        cfg.mqtt_pubs = mqtt_pubs;
        cfg.tls_psks = tls_psks;
        cfg.tuya_legacy_identity_psk = tuya_legacy_identity_psk;
        netstack::NetStack *net = new netstack::NetStack(cfg, &EspBackend::wifi_net_log, this);
        net->on_frame = &EspBackend::wifi_on_frame;
        net->on_frame_ctx = this;
        wifi_peer_ = new WifiPeer(mac, net, &EspBackend::wifi_inject, this,
                                  &EspBackend::wifi_net_log, this, role.empty() ? "auto" : role,
                                  ssid, channel, pcap, &EspBackend::wifi_now_us, this,
                                  0, passphrase);
        wifi_peer_->set_air_encryption(true);
        publish_status();
    }
    void set_pcap_ip(const std::string &path) {
        delete ip_pcap_;
        ip_pcap_ = new netstack::EthPcap(path);
        net_log(strf("[NET] writing the bridge's frames to %s", path.c_str()));
    }
    bool forward_listening() const {
        ScopedLock lock(control_);
        return published_.forward_listening;
    }
    void close_network() {
        if (wifi_peer_) {
            wifi_peer_->close();
            delete wifi_peer_;
            wifi_peer_ = 0;
        }
        if (ip_pcap_) {
            ip_pcap_->close();
            delete ip_pcap_;
            ip_pcap_ = 0;
        }
        ScopedLock lock(control_);
        published_.forward_listening = false;
    }
};

bool validate_options(const BuildOptions &options, const KeyCoefs *key, std::string *err)
{
    const char *unsupported = 0;
    if (key) unsupported = "-key is a Beken flash cipher option; ESP images use their own image format.";
    else if (options.ble_core > 0) unsupported = "--ble-core selects Beken RivieraWaves hardware, unavailable on ESP.";
    else if (options.xvr_selfclear) unsupported = "--xvr-selfclear selects Beken RF hardware, unavailable on ESP.";
    else if (!options.deep_sleep_wakes.empty()) unsupported = "ESP deep-sleep wake scheduling is not implemented yet.";
    else if (options.uart1_hex) unsupported = "ESP UART hex formatting is not implemented yet.";
    if (unsupported && err) *err = unsupported;
    return unsupported == 0;
}
}

EmulatorBackend *build_esp_backend(const std::string &path, const BuildOptions &options,
    const KeyCoefs *key, std::string *err, void (*log)(const std::string &),
    bool, std::string *exception_type)
{
    if (!validate_options(options, key, err)) return 0;
    Bytes bytes;
    if (!read_file(path, bytes)) {
        if (exception_type) *exception_type = "OSError";
        if (err) *err = options.wifi
            ? "Cannot read Wi-Fi firmware image '" + path + "'."
            : "Cannot read firmware image '" + path + "'.";
        return 0;
    }
    esp::FlashImage layout;
    esp::Chip chip = options.chip == "ESP32-S3" ? esp::CHIP_ESP32S3 :
                     (options.chip == "ESP32" ? esp::CHIP_ESP32 : esp::CHIP_ESP8266);
    if (!esp::parse_flash(bytes, chip, layout, err)) {
        /* An encrypted flash has no readable image header; the ROM decrypts it. */
        if (!options.rom_boot || chip != esp::CHIP_ESP32S3) return 0;
        layout = esp::FlashImage();
        layout.chip = chip;
        if (err) err->clear();
    }
    EspBackend *backend = new EspBackend(options);
    if (!backend->load(bytes, layout, err)) { delete backend; return 0; }
    if (log) log(strf("Loaded %s flash: %u image(s), %u partition(s).", options.chip.c_str(),
        (unsigned)layout.images.size(), (unsigned)layout.partitions.size()));
    return backend;
}
