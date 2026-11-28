// Unpacking DEFLATE (RFC 1951) as a .zip stores it under method 8, with no
// header or trailer of its own, and the CRC-32 a .zip keeps of each file.
// Written out here because the runtime links no zlib.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace ps2x::launcher
{
    // read(to, room) fills up to `room` bytes with the stream's next ones and
    // returns how many, 0 at its end; write(from, size) takes the next bytes
    // of what it unpacks to, in order, and returns false to stop. True when
    // the stream was a whole one and all of it was written. Nothing is
    // trusted: a damaged stream ends in false, never in a read or a write
    // outside a buffer.
    bool inflateRaw(const std::function<size_t(uint8_t *, size_t)> &read,
                    const std::function<bool(const uint8_t *, size_t)> &write);

    // Start with 0; give the result back in for more of the same data.
    uint32_t zipCrc32(uint32_t crc, const void *data, size_t size);
}
