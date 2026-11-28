// DEFLATE and CRC-32: see update/inflate.h.
#include "update/inflate.h"

#include <cstring>
#include <vector>

namespace ps2x::launcher
{
    namespace
    {
        constexpr int kFastBits = 10; // codes this long or shorter are found in one look
        constexpr int kMaxBits = 15;

        // The stream, a bit at a time from each byte's lowest.
        struct Bits
        {
            const std::function<size_t(uint8_t *, size_t)> &read;
            std::vector<uint8_t> buffer = std::vector<uint8_t>(1u << 16);
            size_t at = 0, end = 0;
            bool ended = false;
            uint64_t hold = 0; // the next bits, the first of them lowest; zero past `held`
            int held = 0;

            void fill()
            {
                while (held <= 56)
                {
                    if (at == end)
                    {
                        if (ended)
                            return;
                        end = read(buffer.data(), buffer.size());
                        at = 0;
                        if (end == 0 || end > buffer.size())
                        {
                            end = 0;
                            ended = true;
                            return;
                        }
                    }
                    hold |= static_cast<uint64_t>(buffer[at++]) << held;
                    held += 8;
                }
            }
            bool need(int count)
            {
                if (held < count)
                    fill();
                return held >= count;
            }
            uint32_t peek(int count) const { return static_cast<uint32_t>(hold) & ((1u << count) - 1u); }
            void drop(int count)
            {
                hold >>= count;
                held -= count;
            }
            // up to 16 bits
            bool take(int count, uint32_t *value)
            {
                if (!need(count))
                    return false;
                *value = peek(count);
                drop(count);
                return true;
            }
        };

        // What has been unpacked: the last 64 KB, which is more than a match
        // may reach back (32 KB), handed on each time it has gone round.
        struct Window
        {
            const std::function<bool(const uint8_t *, size_t)> &write;
            std::vector<uint8_t> bytes = std::vector<uint8_t>(1u << 16);
            size_t at = 0;
            uint64_t total = 0;

            bool flush()
            {
                const bool written = at == 0 || write(bytes.data(), at);
                at = 0;
                return written;
            }
            bool put(uint8_t byte)
            {
                bytes[at++] = byte;
                ++total;
                return at != bytes.size() || flush();
            }
            bool copy(unsigned length, unsigned distance)
            {
                if (distance == 0 || distance > total)
                    return false; // from before the start
                for (; length != 0; --length)
                    if (!put(bytes[(at - distance) & 0xFFFFu]))
                        return false;
                return true;
            }
        };

        // A Huffman code as DEFLATE gives one: a length for each symbol, the
        // codes of a length in the symbols' order.
        struct Code
        {
            uint16_t fast[1 << kFastBits]; // by the next bits: symbol << 4 | length; 0 where the code is longer, or none
            uint16_t count[kMaxBits + 1];  // codes of each length
            uint16_t symbol[288];          // by length, then by value

            bool build(const uint8_t *lengths, int symbols)
            {
                std::memset(fast, 0, sizeof(fast));
                std::memset(count, 0, sizeof(count));
                for (int i = 0; i < symbols; ++i)
                {
                    if (lengths[i] > kMaxBits)
                        return false;
                    ++count[lengths[i]];
                }
                count[0] = 0;
                int room = 1;
                for (int length = 1; length <= kMaxBits; ++length)
                {
                    room = room * 2 - count[length];
                    if (room < 0)
                        return false; // more codes of a length than there can be
                }
                uint16_t start[kMaxBits + 2] = {};
                for (int length = 1; length <= kMaxBits; ++length)
                    start[length + 1] = static_cast<uint16_t>(start[length] + count[length]);
                for (int i = 0; i < symbols; ++i)
                    if (lengths[i] != 0)
                        symbol[start[lengths[i]]++] = static_cast<uint16_t>(i);
                unsigned code = 0, index = 0;
                for (int length = 1; length <= kFastBits; ++length)
                {
                    for (unsigned n = 0; n < count[length]; ++n, ++code, ++index)
                    {
                        // The stream has a code's first bit first, which is the lowest of what peek() gives.
                        unsigned turned = 0;
                        for (int bit = 0; bit < length; ++bit)
                            turned |= ((code >> bit) & 1u) << (length - 1 - bit);
                        for (unsigned at = turned; at < (1u << kFastBits); at += 1u << length)
                            fast[at] = static_cast<uint16_t>(symbol[index] << 4 | length);
                    }
                    code <<= 1;
                }
                return true;
            }

            // The next symbol; -1 if the bits are no code of this, or run out.
            int next(Bits &in) const
            {
                in.need(kMaxBits);
                const uint16_t entry = fast[in.peek(kFastBits)];
                if (entry != 0 && (entry & 15) <= in.held)
                {
                    in.drop(entry & 15);
                    return entry >> 4;
                }
                int code = 0, first = 0, index = 0;
                for (int length = 1; length <= kMaxBits; ++length)
                {
                    if (in.held < length)
                        return -1;
                    code |= static_cast<int>(in.hold >> (length - 1)) & 1;
                    const int codes = count[length];
                    if (code - codes < first)
                    {
                        in.drop(length);
                        return symbol[index + (code - first)];
                    }
                    index += codes;
                    first = (first + codes) << 1;
                    code <<= 1;
                }
                return -1;
            }
        };

        constexpr uint16_t kLengthBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
                                              31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        constexpr uint16_t kDistanceBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                                193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        constexpr uint8_t kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

        // A block's symbols: bytes as they are, and matches (so many bytes
        // again from so far back), until the one that ends it.
        bool block(Bits &in, Window &out, const Code &literals, const Code &distances)
        {
            for (;;)
            {
                int symbol = literals.next(in);
                if (symbol < 0)
                    return false;
                if (symbol < 256)
                {
                    if (!out.put(static_cast<uint8_t>(symbol)))
                        return false;
                    continue;
                }
                if (symbol == 256)
                    return true;
                symbol -= 257;
                uint32_t extra = 0;
                if (symbol >= 29 || !in.take(kLengthExtra[symbol], &extra))
                    return false;
                const unsigned length = kLengthBase[symbol] + extra;
                const int far = distances.next(in);
                if (far < 0 || far >= 30 || !in.take(kDistanceExtra[far], &extra))
                    return false;
                if (!out.copy(length, kDistanceBase[far] + extra))
                    return false;
            }
        }

        // The codes of a block that brings its own.
        bool readCodes(Bits &in, Code &literals, Code &distances)
        {
            static const uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint32_t literalCount = 0, distanceCount = 0, lengthCount = 0;
            if (!in.take(5, &literalCount) || !in.take(5, &distanceCount) || !in.take(4, &lengthCount))
                return false;
            literalCount += 257u;
            distanceCount += 1u;
            lengthCount += 4u;
            if (literalCount > 286u || distanceCount > 30u)
                return false;
            uint8_t ofLengths[19] = {};
            for (uint32_t i = 0; i < lengthCount; ++i)
            {
                uint32_t length = 0;
                if (!in.take(3, &length))
                    return false;
                ofLengths[kOrder[i]] = static_cast<uint8_t>(length);
            }
            Code lengthCode;
            if (!lengthCode.build(ofLengths, 19))
                return false;
            uint8_t lengths[286 + 30] = {};
            const uint32_t all = literalCount + distanceCount;
            for (uint32_t index = 0; index < all;)
            {
                const int symbol = lengthCode.next(in);
                if (symbol < 0)
                    return false;
                if (symbol < 16)
                {
                    lengths[index++] = static_cast<uint8_t>(symbol);
                    continue;
                }
                uint32_t repeat = 0;
                uint8_t value = 0;
                if (symbol == 16)
                {
                    if (index == 0 || !in.take(2, &repeat))
                        return false;
                    value = lengths[index - 1];
                    repeat += 3u;
                }
                else if (symbol == 17)
                {
                    if (!in.take(3, &repeat))
                        return false;
                    repeat += 3u;
                }
                else
                {
                    if (!in.take(7, &repeat))
                        return false;
                    repeat += 11u;
                }
                if (index + repeat > all)
                    return false;
                for (; repeat != 0; --repeat)
                    lengths[index++] = value;
            }
            if (lengths[256] == 0)
                return false; // a block that could never end
            return literals.build(lengths, static_cast<int>(literalCount)) &&
                   distances.build(lengths + literalCount, static_cast<int>(distanceCount));
        }

        // The codes of a block that uses the standard's.
        struct FixedCodes
        {
            Code literals, distances;
            FixedCodes()
            {
                uint8_t lengths[288];
                for (int i = 0; i < 288; ++i)
                    lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                literals.build(lengths, 288);
                std::memset(lengths, 5, 30);
                distances.build(lengths, 30);
            }
        };
    }

    bool inflateRaw(const std::function<size_t(uint8_t *, size_t)> &read,
                    const std::function<bool(const uint8_t *, size_t)> &write)
    {
        static const FixedCodes fixed;
        Bits in{read};
        Window out{write};
        for (;;)
        {
            uint32_t last = 0, kind = 0;
            if (!in.take(1, &last) || !in.take(2, &kind))
                return false;
            if (kind == 0)
            {
                // Bytes as they are, from the next whole byte: how many, and that number's complement.
                in.drop(in.held & 7);
                uint32_t size = 0, check = 0;
                if (!in.take(16, &size) || !in.take(16, &check) || (size ^ 0xFFFFu) != check)
                    return false;
                for (; size != 0; --size)
                {
                    uint32_t byte = 0;
                    if (!in.take(8, &byte) || !out.put(static_cast<uint8_t>(byte)))
                        return false;
                }
            }
            else if (kind == 1)
            {
                if (!block(in, out, fixed.literals, fixed.distances))
                    return false;
            }
            else if (kind == 2)
            {
                Code literals, distances;
                if (!readCodes(in, literals, distances) || !block(in, out, literals, distances))
                    return false;
            }
            else
            {
                return false;
            }
            if (last != 0)
                return out.flush();
        }
    }

    uint32_t zipCrc32(uint32_t crc, const void *data, size_t size)
    {
        struct Table
        {
            uint32_t of[256];
            Table()
            {
                for (uint32_t i = 0; i < 256u; ++i)
                {
                    uint32_t value = i;
                    for (int bit = 0; bit < 8; ++bit)
                        value = (value >> 1) ^ ((value & 1u) ? 0xEDB88320u : 0u);
                    of[i] = value;
                }
            }
        };
        static const Table table;
        const uint8_t *p = static_cast<const uint8_t *>(data);
        crc = ~crc;
        for (; size != 0; --size)
            crc = (crc >> 8) ^ table.of[(crc ^ *p++) & 0xFFu];
        return ~crc;
    }
}
