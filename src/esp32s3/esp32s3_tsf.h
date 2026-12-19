#ifndef ESP32S3_TSF_H
#define ESP32S3_TSF_H

#include "common.h"
#include <map>

namespace esp32s3_tsf {
typedef std::map<u32, u32> Registers;

bool handles(u32 address);
bool read(Registers &registers, u32 address, u64 now_us, u32 &value);
bool write(Registers &registers, u32 address, u32 value, u64 now_us);
void advance(Registers &registers, u64 now_us);
bool next_event(const Registers &registers, u64 &deadline_us);
bool interrupt_pending(const Registers &registers);
}

#endif
