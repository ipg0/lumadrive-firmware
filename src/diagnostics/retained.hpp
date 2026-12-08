#pragma once

#include "core.hpp"
#include <cstring>

namespace diagnostics {
constexpr size_t RETAINED_SLOT_BYTES = 768;
struct retained_slot {
  uint8_t bytes[RETAINED_SLOT_BYTES];
};
static_assert(sizeof(retained_slot) * 2 == 1536);
inline uint32_t retained_crc(const uint8_t* bytes, size_t size) {
  uint32_t crc = UINT32_MAX;
  for (size_t i = 4; i < size + 20; ++i) {
    crc ^= i >= 16 && i < 20 ? 0 : bytes[i];
    for (unsigned bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
  }
  return ~crc;
}
inline bool retained_valid(const retained_slot& slot) {
  const auto* p = slot.bytes;
  const auto size = read_u32(p + 8);
  return read_u32(p) == 0x4149444c && read_u32(p + 4) == 1 && size <= RETAINED_SLOT_BYTES - 20 &&
         read_u32(p + 16) == retained_crc(p, size);
}
inline int retained_latest(const retained_slot* slots) {
  const bool a = retained_valid(slots[0]), b = retained_valid(slots[1]);
  if (!a)
    return b ? 1 : -1;
  return b && sequence_after(read_u32(slots[1].bytes + 12), read_u32(slots[0].bytes + 12)) ? 1 : 0;
}
inline void retained_write(retained_slot& slot, uint32_t generation, const uint8_t* payload,
                           size_t size) {
  if (size > RETAINED_SLOT_BYTES - 20)
    return;
  write_u32(slot.bytes, 0); // Commit magic last; an interrupted overwrite is invalid.
  write_u32(slot.bytes + 4, 1);
  write_u32(slot.bytes + 8, size);
  write_u32(slot.bytes + 12, generation);
  memcpy(slot.bytes + 20, payload, size);
  write_u32(slot.bytes + 16, retained_crc(slot.bytes, size));
  __sync_synchronize();
  write_u32(slot.bytes, 0x4149444c);
}
struct write_budget {
  uint32_t attempts = 0;
  uint64_t not_before_ms = 600000;
  bool claim(uint64_t now) {
    if (attempts >= 8 || now < not_before_ms)
      return false;
    ++attempts;
    not_before_ms = now + 3600000;
    return true;
  }
  void stable_day(uint64_t now) {
    if (now >= 86400000ULL)
      attempts = 0;
  }
};
} // namespace diagnostics
