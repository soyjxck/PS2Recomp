#include "install/sha1.h"

#include <cstring>

namespace ps2x::launcher
{
    namespace
    {
        uint32_t rotl(uint32_t value, int bits)
        {
            return (value << bits) | (value >> (32 - bits));
        }
    }

    Sha1::Sha1()
        : m_state{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u}
    {
    }

    void Sha1::block(const uint8_t *p)
    {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = static_cast<uint32_t>(p[i * 4]) << 24 | static_cast<uint32_t>(p[i * 4 + 1]) << 16 |
                   static_cast<uint32_t>(p[i * 4 + 2]) << 8 | static_cast<uint32_t>(p[i * 4 + 3]);
        for (int i = 16; i < 80; ++i)
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

        uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3], e = m_state[4];
        for (int i = 0; i < 80; ++i)
        {
            uint32_t f, k;
            if (i < 20)
            {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            }
            else if (i < 40)
            {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            }
            else if (i < 60)
            {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            }
            else
            {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const uint32_t next = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = next;
        }
        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
        m_state[4] += e;
    }

    void Sha1::update(const void *data, size_t size)
    {
        const uint8_t *p = static_cast<const uint8_t *>(data);
        m_bytes += size;
        while (size != 0)
        {
            if (m_fill == 0 && size >= 64)
            {
                block(p);
                p += 64;
                size -= 64;
                continue;
            }
            const size_t take = size < 64 - m_fill ? size : 64 - m_fill;
            std::memcpy(m_buffer + m_fill, p, take);
            m_fill += take;
            p += take;
            size -= take;
            if (m_fill == 64)
            {
                block(m_buffer);
                m_fill = 0;
            }
        }
    }

    std::string Sha1::hex()
    {
        const uint64_t bits = m_bytes * 8u;
        const uint8_t one = 0x80u, zero = 0u;
        update(&one, 1);
        while (m_fill != 56)
            update(&zero, 1);
        uint8_t length[8];
        for (int i = 0; i < 8; ++i)
            length[i] = static_cast<uint8_t>(bits >> (56 - i * 8));
        update(length, sizeof(length));

        static const char digits[] = "0123456789abcdef";
        std::string out;
        for (const uint32_t word : m_state)
            for (int shift = 28; shift >= 0; shift -= 4)
                out += digits[(word >> shift) & 15u];
        return out;
    }
}
