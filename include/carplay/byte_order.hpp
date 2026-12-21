#ifndef CARPLAY_BYTE_ORDER_HPP
#define CARPLAY_BYTE_ORDER_HPP

// Unchecked fixed-width reads from a byte pointer; the caller guarantees 2/4/8 readable bytes.
// Independent of host endianness.

#include <stdint.h>

namespace carplay {

inline uint16_t readU16Be(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t readU32Be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t readU64Be(const uint8_t* p) {
    return (static_cast<uint64_t>(readU32Be(p)) << 32) | readU32Be(p + 4);
}

inline uint16_t readU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t readU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t readU64Le(const uint8_t* p) {
    return static_cast<uint64_t>(readU32Le(p)) | (static_cast<uint64_t>(readU32Le(p + 4)) << 32);
}

}  // namespace carplay

#endif  // CARPLAY_BYTE_ORDER_HPP
