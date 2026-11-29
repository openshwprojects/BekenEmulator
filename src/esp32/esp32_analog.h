#ifndef BK_ESP32_ANALOG_H
#define BK_ESP32_ANALOG_H
#include "common.h"
#include <map>
#include <string>
namespace esp32_analog {
enum Result { UNHANDLED, OK, ERROR };
struct RadioState {
    u32 frequency_khz;
    bool enabled,calibration_held,calibration_pending;
    RadioState():frequency_khz(0),enabled(false),calibration_held(false),calibration_pending(false){}
};
/* Observe the programmed RFSDM/RFPLL cells and advance a pending lock. */
RadioState radio_state(std::map<u32,u32> &registers,u32 xtal_khz,u64 now_us);
Result read(const std::map<u32,u32> &registers,u32 address,u32 &value);
Result write(std::map<u32,u32> &registers,u32 address,u32 value,std::string &error,
             u64 now_us=0,u32 xtal_khz=40000);
}
#endif
