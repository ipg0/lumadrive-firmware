#include "core.hpp"

namespace diagnostics {
uint32_t crc32(const uint8_t* bytes, size_t size) {
  uint32_t crc = UINT32_MAX;
  for (size_t i = 0; i < size; ++i) {
    crc ^= bytes[i];
    for (unsigned bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
  }
  return ~crc;
}
void write_u32(uint8_t* out, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    out[i] = uint8_t(value >> (i * 8));
}
void write_u64(uint8_t* out, uint64_t value) {
  for (unsigned i = 0; i < 8; ++i)
    out[i] = uint8_t(value >> (i * 8));
}
uint32_t read_u32(const uint8_t* in) {
  uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= uint32_t(in[i]) << (i * 8);
  return value;
}
uint64_t read_u64(const uint8_t* in) {
  return uint64_t(read_u32(in)) | (uint64_t(read_u32(in + 4)) << 32);
}
bool sequence_after(uint32_t a, uint32_t b) { return a != b && uint32_t(a - b) < 0x80000000U; }
} // namespace diagnostics
