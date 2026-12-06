#pragma once

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

// What one thread sends another in order: records of a kind, a number and
// some bytes, appended to one buffer that the receiver takes whole
// (std::swap with an empty one of its own, which it has finished with). The
// two buffers keep the size they have grown to, so once they have, a record
// costs its copy and nothing else: no allocation by the sender to be freed by
// the receiver, thousands of times a frame.
//
// A record can also come with a buffer of the sender's (appendOwned), which
// is then not copied at all: a display list gathered from a DMA chain is
// megabytes, and was copied once already to gather it. The receiver gives
// those buffers (`owned`) back to where the sender takes them from when it
// is done with the records.
//
// Neither side is protected here; the owner holds its lock around append()
// and the swap.
struct RecordQueue
{
    struct Record
    {
        uint32_t kind = 0;
        uint64_t value = 0;
        const uint8_t *data = nullptr; // 16-byte aligned, as a buffer of its own was
        uint32_t size = 0;
    };

    std::vector<uint8_t> bytes;
    std::vector<std::vector<uint8_t>> owned; // the buffers of the records appended with appendOwned
    uint64_t count = 0;

    bool empty() const { return count == 0u; }

    void clear()
    {
        bytes.clear();
        owned.clear();
        count = 0u;
    }

    void append(uint32_t kind, uint64_t value, const uint8_t *data, uint32_t size)
    {
        // (Inserted, not resized into: the bytes are written once.)
        const Header header{size, kind, value};
        const uint8_t *const head = reinterpret_cast<const uint8_t *>(&header);
        bytes.insert(bytes.end(), head, head + sizeof(header));
        if (size != 0u)
            bytes.insert(bytes.end(), data, data + size);
        bytes.resize((bytes.size() + 15u) & ~static_cast<size_t>(15u));
        ++count;
    }

    // A record whose bytes are `buffer`, which is the queue's from here on
    // (it is left empty). Such a record has no number of its own: the reader
    // gives 0.
    void appendOwned(uint32_t kind, std::vector<uint8_t> &&buffer)
    {
        const Header header{static_cast<uint32_t>(buffer.size()), kind | kOwned, owned.size()};
        const uint8_t *const head = reinterpret_cast<const uint8_t *>(&header);
        bytes.insert(bytes.end(), head, head + sizeof(header));
        owned.push_back(std::move(buffer));
        buffer = {};
        ++count;
    }

    // The records in the order they were appended: next() until it is false.
    struct Reader
    {
        const RecordQueue &queue;
        size_t at = 0;

        bool next(Record &record)
        {
            const std::vector<uint8_t> &bytes = queue.bytes;
            if (at + sizeof(Header) > bytes.size())
                return false;
            Header header;
            std::memcpy(&header, bytes.data() + at, sizeof(header));
            record.size = header.size;
            if ((header.kind & kOwned) != 0u)
            {
                record.kind = header.kind & ~kOwned;
                record.value = 0u;
                record.data = queue.owned[static_cast<size_t>(header.value)].data();
                at += sizeof(Header);
                return true;
            }
            record.kind = header.kind;
            record.value = header.value;
            record.data = bytes.data() + at + sizeof(Header);
            at += sizeof(Header) + ((static_cast<size_t>(header.size) + 15u) & ~static_cast<size_t>(15u));
            return true;
        }
    };

    Reader read() const { return Reader{*this}; }

private:
    struct Header
    {
        uint32_t size;
        uint32_t kind;
        uint64_t value; // of a record with a buffer of its own: which of `owned`
    };
    static_assert(sizeof(Header) == 16u, "a record's bytes start where its header did, 16 further on");

    // In a header's kind: the bytes are a buffer in `owned`, not behind the header.
    static constexpr uint32_t kOwned = 0x80000000u;
};
