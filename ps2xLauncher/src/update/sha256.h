// SHA-256, to check an update's download against the digest GitHub lists
// for it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ps2x::launcher
{
    class Sha256
    {
    public:
        Sha256();
        void update(const void *data, size_t size);
        // Finishes the hash; lowercase hex.
        std::string hex();

    private:
        void block(const uint8_t *p);

        uint32_t m_state[8];
        uint64_t m_bytes = 0;
        uint8_t m_buffer[64];
        size_t m_fill = 0;
    };
}
