// LZARI, Haruhiko Okumura's (1989): an LZSS window of 4096 bytes whose
// literals and lengths, and positions, are arithmetic coded on adaptive
// models. Action Replay MAX packs its saves with it (saves.h). Only the
// decoder: a save goes out as a .psu.
#include "saves/saves.h"

#include <algorithm>
#include <array>

namespace ps2x::launcher::saves
{
    namespace
    {
        constexpr int kWindow = 4096;        // N
        constexpr int kLongest = 60;         // F: the longest match
        constexpr int kShortest = 3;         // THRESHOLD + 1
        constexpr int kSymbols = 256 - kShortest + 1 + kLongest; // N_CHAR: the literals, then the lengths
        constexpr uint32_t kQ1 = 1u << 15, kQ2 = 2 * kQ1, kQ3 = 3 * kQ1, kQ4 = 4 * kQ1;
        constexpr uint32_t kMostCount = kQ1 - 1;

        class Decoder
        {
        public:
            Decoder(const uint8_t *in, size_t size) : m_in(in), m_size(size)
            {
                // Symbol i (1 to kSymbols) is character i - 1 to begin with,
                // each seen once; sym_freq[0] is a sentinel.
                m_cum[kSymbols] = 0;
                for (int sym = kSymbols; sym >= 1; --sym)
                {
                    m_toChar[sym] = sym - 1;
                    m_freq[sym] = 1;
                    m_cum[sym - 1] = m_cum[sym] + m_freq[sym];
                }
                m_freq[0] = 0;
                // Positions: nearer ones likelier, and fixed.
                m_position[kWindow] = 0;
                for (int i = kWindow; i >= 1; --i)
                    m_position[i - 1] = m_position[i] + 10000u / static_cast<uint32_t>(i + 200);
                for (int i = 0; i < 15 + 2; ++i)
                    m_value = 2 * m_value + bit();
            }

            bool overrun() const { return m_byte > m_size + 8; }

            int character()
            {
                const uint32_t range = m_high - m_low;
                const uint32_t target = static_cast<uint32_t>(
                    (static_cast<uint64_t>(m_value - m_low + 1) * m_cum[0] - 1) / range);
                // The symbol whose span holds `target`: m_cum falls as sym rises.
                int lo = 1, hi = kSymbols;
                while (lo < hi)
                {
                    const int mid = (lo + hi) / 2;
                    if (m_cum[mid] > target)
                        lo = mid + 1;
                    else
                        hi = mid;
                }
                const int sym = lo;
                m_high = m_low + static_cast<uint32_t>(static_cast<uint64_t>(range) * m_cum[sym - 1] / m_cum[0]);
                m_low += static_cast<uint32_t>(static_cast<uint64_t>(range) * m_cum[sym] / m_cum[0]);
                normalise();
                const int ch = m_toChar[sym];
                update(sym);
                return ch;
            }

            int position()
            {
                const uint32_t range = m_high - m_low;
                const uint32_t target = static_cast<uint32_t>(
                    (static_cast<uint64_t>(m_value - m_low + 1) * m_position[0] - 1) / range);
                int lo = 1, hi = kWindow;
                while (lo < hi)
                {
                    const int mid = (lo + hi) / 2;
                    if (m_position[mid] > target)
                        lo = mid + 1;
                    else
                        hi = mid;
                }
                const int position = lo - 1;
                m_high = m_low + static_cast<uint32_t>(static_cast<uint64_t>(range) * m_position[position] / m_position[0]);
                m_low += static_cast<uint32_t>(static_cast<uint64_t>(range) * m_position[position + 1] / m_position[0]);
                normalise();
                return position;
            }

        private:
            // The input's bits, the high bit of each byte first; 0s after its end.
            uint32_t bit()
            {
                if (m_mask == 0)
                {
                    m_buffer = m_byte < m_size ? m_in[m_byte] : 0;
                    ++m_byte;
                    m_mask = 0x80;
                }
                const uint32_t b = (m_buffer & m_mask) != 0 ? 1u : 0u;
                m_mask >>= 1;
                return b;
            }

            void normalise()
            {
                for (;;)
                {
                    if (m_low >= kQ2)
                    {
                        m_value -= kQ2;
                        m_low -= kQ2;
                        m_high -= kQ2;
                    }
                    else if (m_low >= kQ1 && m_high <= kQ3)
                    {
                        m_value -= kQ1;
                        m_low -= kQ1;
                        m_high -= kQ1;
                    }
                    else if (m_high > kQ2)
                        break;
                    m_low += m_low;
                    m_high += m_high;
                    m_value = 2 * m_value + bit();
                }
            }

            void update(int sym)
            {
                if (m_cum[0] >= kMostCount)
                {
                    uint32_t c = 0;
                    for (int i = kSymbols; i > 0; --i)
                    {
                        m_cum[i] = c;
                        m_freq[i] = (m_freq[i] + 1) >> 1;
                        c += m_freq[i];
                    }
                    m_cum[0] = c;
                }
                int i = sym;
                while (m_freq[i] == m_freq[i - 1])
                    --i;
                if (i < sym)
                    std::swap(m_toChar[i], m_toChar[sym]);
                ++m_freq[i];
                while (--i >= 0)
                    ++m_cum[i];
            }

            const uint8_t *m_in;
            size_t m_size;
            size_t m_byte = 0;
            uint32_t m_buffer = 0, m_mask = 0;
            uint32_t m_low = 0, m_high = kQ4, m_value = 0;
            std::array<int, kSymbols + 1> m_toChar{};
            std::array<uint32_t, kSymbols + 1> m_freq{}, m_cum{};
            std::array<uint32_t, kWindow + 1> m_position{};
        };
    }

    bool lzariDecode(const uint8_t *in, size_t inSize, size_t size, std::vector<uint8_t> *out)
    {
        out->clear();
        out->reserve(size);
        Decoder decoder(in, inSize);
        // Spaces before the first byte's place, as LZARI.C starts its window
        // (what is after it is written before it is read).
        std::array<uint8_t, kWindow> window{};
        std::fill(window.begin(), window.begin() + (kWindow - kLongest), static_cast<uint8_t>(' '));
        int r = kWindow - kLongest;
        while (out->size() < size)
        {
            const int c = decoder.character();
            if (c < 256)
            {
                out->push_back(static_cast<uint8_t>(c));
                window[static_cast<size_t>(r)] = static_cast<uint8_t>(c);
                r = (r + 1) & (kWindow - 1);
            }
            else
            {
                const int from = (r - decoder.position() - 1) & (kWindow - 1);
                const int length = c - 256 + kShortest;
                for (int k = 0; k < length && out->size() < size; ++k)
                {
                    const uint8_t b = window[static_cast<size_t>((from + k) & (kWindow - 1))];
                    out->push_back(b);
                    window[static_cast<size_t>(r)] = b;
                    r = (r + 1) & (kWindow - 1);
                }
            }
            if (decoder.overrun())
                return false;
        }
        return true;
    }
}
