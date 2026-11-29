#ifndef BK_ESP32_BLUETOOTH_H
#define BK_ESP32_BLUETOOTH_H
#include "common.h"
#include <map>
#include <string>

/* Classic ESP32 RWBT clock and modem-sleep hardware. The guest ROM still
 * owns controller tasks, HCI commands and their responses. */
namespace esp32_bluetooth {
enum Result { UNHANDLED, OK, ERROR };
Result read(std::map<u32,u32> &registers,u32 address,u32 &value,u64 now_us);
Result write(std::map<u32,u32> &registers,u32 address,u32 value,
             std::string &error,u64 now_us,unsigned xtal_mhz=40);
void reset(std::map<u32,u32> &registers,u64 now_us);
void advance(std::map<u32,u32> &registers,u64 now_us);
/* Absolute event time, or ~u64(0) when no hardware action is pending. */
u64 next_event(const std::map<u32,u32> &registers);
bool interrupt(const std::map<u32,u32> &registers);
/* Unwrapped timing-generator time, for hardware using its native slots. */
u64 clock_us(const std::map<u32,u32> &registers,bool ble,u64 now_us);
}
#endif
