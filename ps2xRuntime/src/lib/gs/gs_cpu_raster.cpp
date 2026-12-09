// Fast paths of the CPU rasteriser.
//
// GSCpuBackend's original DrawTriangle/DrawSprite walk a bounding box and send
// every pixel through SampleTexture and WritePixel, which look the surface
// formats up again per pixel through function pointers. They stay as the
// reference (PS2X_GS_REFERENCE=1 forces them). The paths here produce the same
// pixels from a pipeline resolved once per primitive:
//
//   - surfaces (frame, depth, texture) become a SurfaceLayout, so a pixel
//     address is two shifts and a table read;
//   - tests, blending, fog and the texture function are decoded up front;
//   - a triangle is walked span by span instead of over its bounding box,
//     and pixels are shaded a block of eight at a time;
//   - a texture that is exactly an image the game uploaded is sampled from a
//     decoded RGBA copy of that image, found by the image's hash wherever in
//     VRAM it was put this time; any other is sampled from VRAM, an indexed
//     one through a snapshot of the CLUT;
//   - primitives are queued and drawn by a pool of threads in the background,
//     as are the images the game uploads (see RasterQueue).
//
// One deliberate difference: a pixel centre exactly on an edge belongs to the
// triangle only for top and left edges, so two triangles that share an edge do
// not both draw it (the reference accepts it on every edge and blends shared
// edges twice).

#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "runtime/ps2_settings.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

using namespace GSInternal;

namespace
{
    constexpr uint32_t kVramMask = static_cast<uint32_t>(GSMem::MEMORY_SIZE) - 1u;

    inline uint32_t rgba5551To8888(uint32_t c)
    {
        return ((c & 0x1Fu) << 3) | (((c >> 5) & 0x1Fu) << 11) | (((c >> 10) & 0x1Fu) << 19) | (((c >> 15) & 0x1u) << 31);
    }

    inline uint32_t rgba8888To5551(uint32_t c)
    {
        return ((c & 0xFFu) >> 3) | ((((c >> 8) & 0xFFu) >> 3) << 5) | ((((c >> 16) & 0xFFu) >> 3) << 10) | (((c >> 24) & 0xFFu) >> 7 << 15);
    }

    inline uint32_t applyTexa(const GSTexaReg &texa, uint8_t psm, uint32_t texel)
    {
        if (psm == GS_PSM_CT32)
            return texel;

        const bool rgbZero = (texel & 0x00FFFFFFu) == 0u;
        uint32_t a = texel >> 24;
        switch (psm)
        {
        case GS_PSM_CT24:
            a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
            if ((a & 0x80u) != 0u)
                a = texa.ta1;
            else
                a = (texa.aem && rgbZero) ? 0u : texa.ta0;
            break;
        default:
            break;
        }
        return (texel & 0x00FFFFFFu) | (a << 24);
    }

    inline uint32_t read32(const uint8_t *vram, uint32_t unit)
    {
        uint32_t value;
        std::memcpy(&value, vram + ((unit * 4u) & (kVramMask - 3u)), sizeof(value));
        return value;
    }

    inline void write32(uint8_t *vram, uint32_t unit, uint32_t value)
    {
        std::memcpy(vram + ((unit * 4u) & (kVramMask - 3u)), &value, sizeof(value));
    }

    inline uint32_t read16(const uint8_t *vram, uint32_t unit)
    {
        uint16_t value;
        std::memcpy(&value, vram + ((unit * 2u) & (kVramMask - 1u)), sizeof(value));
        return value;
    }

    inline void write16(uint8_t *vram, uint32_t unit, uint32_t value)
    {
        const uint16_t narrow = static_cast<uint16_t>(value);
        std::memcpy(vram + ((unit * 2u) & (kVramMask - 1u)), &narrow, sizeof(narrow));
    }

    enum class FrameKind : uint8_t
    {
        C32,
        C24,
        C16,
    };

    enum class DepthKind : uint8_t
    {
        Z32,
        Z24,
        Z16,
    };

    enum class TextureKind : uint8_t
    {
        Direct32, // CT32, Z32
        Direct24, // CT24, Z24
        Direct16, // CT16, CT16S, Z16, Z16S
        Index8,   // T8
        Index8H,  // T8H
        Index4,   // T4
        Index4HL, // T4HL
        Index4HH, // T4HH
    };

    inline int wrapCoordinate(int coordinate, int size, uint8_t mode, int regionMin, int regionMax)
    {
        switch (mode)
        {
        case 0: // REPEAT
            return static_cast<int>(static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(size - 1));
        case 1: // CLAMP
            return coordinate < 0 ? 0 : (coordinate > size - 1 ? size - 1 : coordinate);
        case 2: // REGION_CLAMP
            return std::min(std::max(coordinate, regionMin), regionMax);
        default: // REGION_REPEAT
            return static_cast<int>((static_cast<uint32_t>(coordinate) & static_cast<uint32_t>(regionMin)) | static_cast<uint32_t>(regionMax));
        }
    }

    // a + (b - a) * f / 256 on all four channels, rounded; f is 0..256.
    inline uint32_t lerpColor(uint32_t a, uint32_t b, uint32_t f)
    {
        const uint32_t g = 256u - f;
        const uint32_t rb = (((a & 0x00FF00FFu) * g + (b & 0x00FF00FFu) * f + 0x00800080u) >> 8) & 0x00FF00FFu;
        const uint32_t ag = (((a >> 8) & 0x00FF00FFu) * g + ((b >> 8) & 0x00FF00FFu) * f + 0x00800080u) & 0xFF00FF00u;
        return rb | ag;
    }

    inline int floorToInt(float value)
    {
        const int truncated = static_cast<int>(value);
        return static_cast<float>(truncated) > value ? truncated - 1 : truncated;
    }

    inline uint64_t hashBytes(const uint8_t *data, size_t size, uint64_t hash)
    {
        size_t i = 0;
        for (; i + 8u <= size; i += 8u)
        {
            uint64_t word;
            std::memcpy(&word, data + i, sizeof(word));
            hash = (hash ^ word) * 0x9E3779B97F4A7C15ull;
            hash ^= hash >> 29;
        }
        for (; i < size; ++i)
            hash = (hash ^ data[i]) * 0x100000001B3ull;
        return hash;
    }

    inline uint64_t mixKey(uint64_t hash, uint64_t value)
    {
        hash = (hash ^ value) * 0x9E3779B97F4A7C15ull;
        return hash ^ (hash >> 32);
    }

    // A set of 8 KiB VRAM pages.
    constexpr uint32_t kPageCount = 512u;
    using PageSet = std::array<uint64_t, kPageCount / 64u>;

    // Adds the pages pixels (x0, y0)..(x1, y1) of a surface live in.
    inline void addPages(PageSet &set, const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1)
    {
        const uint32_t firstColumn = static_cast<uint32_t>(std::max(x0, 0)) >> layout.pageWidthShift;
        const uint32_t lastColumn = static_cast<uint32_t>(std::max(x1, 0)) >> layout.pageWidthShift;
        const uint32_t firstRow = static_cast<uint32_t>(std::max(y0, 0)) >> layout.pageHeightShift;
        const uint32_t lastRow = static_cast<uint32_t>(std::max(y1, 0)) >> layout.pageHeightShift;
        for (uint32_t row = firstRow; row <= lastRow; ++row)
        {
            for (uint32_t column = firstColumn; column <= lastColumn; ++column)
            {
                const uint32_t page = (layout.basePage + row * layout.pagesPerRow + column) % kPageCount;
                set[page >> 6] |= 1ull << (page & 63u);
                if (layout.spillsIntoNextPage)
                {
                    const uint32_t next = (page + 1u) % kPageCount;
                    set[next >> 6] |= 1ull << (next & 63u);
                }
            }
        }
    }

    inline bool intersects(const PageSet &a, const PageSet &b)
    {
        for (size_t i = 0; i < a.size(); ++i)
            if ((a[i] & b[i]) != 0u)
                return true;
        return false;
    }
}

namespace
{
    // Pixels are shaded a block of neighbours on one row at a time: every
    // stage is a short loop over the lanes with nothing in it that depends on
    // another lane, which the compiler turns into vector code.
    constexpr int kLanes = 8;

    struct PixelBlock
    {
        alignas(32) float dx[kLanes];
        alignas(32) uint32_t z[kLanes];
        alignas(32) int32_t r[kLanes], g[kLanes], b[kLanes], a[kLanes];
        alignas(32) int32_t fog[kLanes];
        alignas(32) float texU[kLanes], texV[kLanes];
    };
}

// PS2X_GS_PROBE=<x>,<y>[:<secs>[:<count>]]: say what is drawn at one pixel of
// the frame buffer. From that emulated time, the next <count> (64) triangles
// and sprites that reach the pixel are reported with what went into it:
// the vertex colours, the texture and the texel sampled, the blend and the
// tests, the value before and after; for a sprite also its Z and the depth
// it is tested against, which is what a pass laid over the picture goes by.
// For a model that comes out the wrong colour: is it its vertices, its
// texture or the state? While a probe is set everything is drawn a pixel at
// a time (as with PS2X_GS_SCALAR=1), and a sprite that samples its own
// frame by one thread in the general loop. (The pixel is one of any buffer
// drawn into: "fbp" says which.)
namespace
{
    struct PixelProbe
    {
        bool set = false;
        int x = 0, y = 0;
        uint64_t fromTick = 0;
        int count = 64;
        std::atomic<int> left{0};
        std::atomic<bool> armed{false};
    };

    PixelProbe &pixelProbe()
    {
        static PixelProbe probe;
        static const bool parsed = []
        {
            const char *value = std::getenv("PS2X_GS_PROBE");
            double seconds = 0.0;
            if (value != nullptr && std::sscanf(value, "%d,%d:%lf:%d", &probe.x, &probe.y, &seconds, &probe.count) >= 2)
            {
                probe.set = true;
                probe.fromTick = static_cast<uint64_t>(seconds * 59.94);
            }
            return true;
        }();
        (void)parsed;
        return probe;
    }
}

// Called by the EE at each vblank: starts the probe when its time has come.
void ps2xArmGsProbe(uint64_t tick)
{
    PixelProbe &probe = pixelProbe();
    if (probe.set && tick >= probe.fromTick && !probe.armed.exchange(true))
    {
        probe.left.store(probe.count);
        std::fprintf(stderr, "[probe] pixel (%d, %d) from tick %llu\n", probe.x, probe.y, static_cast<unsigned long long>(tick));
    }
}

// Everything a pixel needs, resolved from the draw state once per primitive.
struct GSCpuBackend::FastPipeline
{
    uint8_t *vram = nullptr;
    GSCpuBackend *backend = nullptr;
    // Where the frame and depth buffers are: VRAM, or for a primitive drawn
    // again at a higher resolution the backend's larger copy of them (see
    // GSCpuBackend::m_shadow), which wraps at its own size.
    uint8_t *target = nullptr;
    uint32_t targetMask = kVramMask;

    [[gnu::always_inline]] inline uint32_t tread32(uint32_t unit) const
    {
        uint32_t value;
        std::memcpy(&value, target + ((unit * 4u) & (targetMask - 3u)), sizeof(value));
        return value;
    }
    [[gnu::always_inline]] inline void twrite32(uint32_t unit, uint32_t value) const
    {
        std::memcpy(target + ((unit * 4u) & (targetMask - 3u)), &value, sizeof(value));
    }
    [[gnu::always_inline]] inline uint32_t tread16(uint32_t unit) const
    {
        uint16_t value;
        std::memcpy(&value, target + ((unit * 2u) & (targetMask - 1u)), sizeof(value));
        return value;
    }
    [[gnu::always_inline]] inline void twrite16(uint32_t unit, uint32_t value) const
    {
        const uint16_t narrow = static_cast<uint16_t>(value);
        std::memcpy(target + ((unit * 2u) & (targetMask - 1u)), &narrow, sizeof(narrow));
    }

    // Targets.
    GSMem::SurfaceLayout frame;
    GSMem::SurfaceLayout depth;
    FrameKind frameKind = FrameKind::C32;
    DepthKind depthKind = DepthKind::Z32;
    uint8_t framePsm = 0;
    uint32_t fbmsk = 0;
    bool zmask = false;
    int scissorX0 = 0, scissorX1 = 0, scissorY0 = 0, scissorY1 = 0;

    // Tests.
    bool alphaTest = false;
    uint8_t atst = 1;
    uint8_t aref = 0;
    uint8_t afail = 0;
    bool date = false;
    bool datm = false;
    uint8_t ztst = 1;

    // Blending.
    bool abe = false;
    bool pabe = false;
    uint8_t asel = 0, bsel = 0, csel = 0, dsel = 0, fix = 0;
    int maskAS = 0, maskAD = 0, maskBS = 0, maskBD = 0, maskDS = 0, maskDD = 0;
    bool fba = false;

    // Fog.
    bool fge = false;
    uint8_t fogR = 0, fogG = 0, fogB = 0;

    // Texture.
    bool tme = false;
    bool fst = false;
    bool linear = false;
    uint8_t tfx = 0;
    bool tcc = false;
    uint8_t texPsm = 0;
    TextureKind texKind = TextureKind::Direct32;
    GSMem::SurfaceLayout texture;
    GSTexaReg texa{};
    int texW = 1, texH = 1;
    uint8_t wrapU = 0, wrapV = 0;
    int minU = 0, maxU = 0, minV = 0, maxV = 0;
    uint8_t cpsm = 0, csm = 0, csa = 0;
    uint32_t tbp0 = 0, tbw = 0;
    // Wrapping as mask then clamp (see texel()).
    bool regionRepeat = false;
    int maskU = -1, maskV = -1;
    int lowU = 0, highU = 0, lowV = 0, highV = 0;
    // The decoded copy, when the texture can use one. It never changes.
    // `decoded` is where texel (0, 0) would be: a copy of part of a texture
    // has no such texel, and is only ever asked for the ones it has.
    const uint32_t *decoded = nullptr;
    int decodedStride = 0;                 // texels in a row of it
    DecodedTexture *decodedCopy = nullptr; // what `decoded` is the pixels of
    int decodedU0 = 0, decodedV0 = 0;      // the texel its first pixel is
    // For an indexed texture sampled from VRAM: the CLUT as it was when the
    // primitive was queued (see ClutSnapshotFor). Without one, the backend's
    // live CLUT is used, on the GS thread only.
    const uint32_t *clut = nullptr;
    // The pixels the primitive can touch, for telling a texture that is also
    // the render target.
    int boundsX0 = 0, boundsY0 = 0, boundsX1 = 0, boundsY1 = 0;
    bool textureIsTarget = false;
    // The texels the primitive can sample (the whole texture when it wraps):
    // where its coordinates are taken to, so with a region mode the part of
    // the region they reach, which need not be inside the texture's own
    // rectangle.
    int sampledU0 = 0, sampledV0 = 0, sampledU1 = 0, sampledV1 = 0;
    // The same where a REPEAT axis runs past an end of the texture, as the
    // coordinates are before they wrap (so below 0 or past the size); the
    // sampled texels above are all of the axis then. Empty (last before
    // first) when it does not, or when they cover the axis anyway.
    int reachU0 = 0, reachU1 = -1, reachV0 = 0, reachV1 = -1;

    // Sets the sampled rectangle from the lowest and highest texel
    // coordinates the primitive's pixels can have, as sample() receives them;
    // `slack` widens them where they are only known approximately.
    void setSampledCoordinates(float u0, float v0, float u1, float v1, float slack)
    {
        sampledU0 = 0;
        sampledV0 = 0;
        sampledU1 = texW - 1;
        sampledV1 = texH - 1;
        reachU0 = reachV0 = 0;
        reachU1 = reachV1 = -1;
        if (!tme)
            return;
        if (u0 > u1)
            std::swap(u0, u1);
        if (v0 > v1)
            std::swap(v0, v1);
        auto range = [this, slack](float low, float high, int size, uint8_t wrap, int regionMin, int regionMax, int &first, int &last,
                                   int &reachFirst, int &reachLast)
        {
            // REGION_REPEAT keeps the bits of MIN and sets those of MAX:
            // whatever the coordinates, from MAX to MAX | MIN.
            if (wrap == 3u)
            {
                first = regionMax;
                last = regionMax | regionMin;
                return;
            }
            if (!(low > -32768.0f && high < 32768.0f))
            {
                if (wrap == 2u)
                {
                    first = std::min(regionMin, regionMax);
                    last = std::max(regionMin, regionMax);
                }
                return;
            }
            // sample() reads the texel a coordinate truncates to or, when
            // filtering, the one half a texel before it and the next.
            int lo, hi;
            if (linear)
            {
                lo = floorToInt(low - slack - 0.5f);
                hi = floorToInt(high + slack - 0.5f) + 1;
            }
            else
            {
                lo = floorToInt(low - slack);
                hi = static_cast<int>(high + slack);
            }
            // REGION_CLAMP holds them between MIN and MAX.
            if (wrap == 2u)
            {
                const int regionLow = std::min(regionMin, regionMax), regionHigh = std::max(regionMin, regionMax);
                first = regionMin <= regionMax ? std::min(std::max(lo, regionLow), regionHigh) : regionLow;
                last = regionMin <= regionMax ? std::min(std::max(hi, regionLow), regionHigh) : regionHigh;
                return;
            }
            if (lo < 0 || hi > size - 1)
            {
                // REPEAT brings those in from the far side; CLAMP holds them at the edge.
                if (wrap == 0u && hi - lo + 1 < size)
                {
                    reachFirst = lo;
                    reachLast = hi;
                }
                if (wrap != 1u)
                    return;
                lo = std::min(std::max(lo, 0), size - 1);
                hi = std::min(std::max(hi, 0), size - 1);
            }
            first = lo;
            last = hi;
        };
        range(u0, u1, texW, wrapU, minU, maxU, sampledU0, sampledU1, reachU0, reachU1);
        range(v0, v1, texH, wrapV, minV, maxV, sampledV0, sampledV1, reachV0, reachV1);
    }

    bool setup(GSCpuBackend &owner, const GSDrawState &state);

    // Call once the primitive's bounds and sampled texels are known: decides
    // how the texture is read.
    void useDecodedTexture(int x0, int y0, int x1, int y1)
    {
        boundsX0 = x0;
        boundsY0 = y0;
        boundsX1 = x1;
        boundsY1 = y1;
        if (!tme)
            return;
        // A texture that shares pages with the pixels being drawn changes
        // under every pixel written.
        {
            PageSet sampled{};
            PageSet target{};
            addPages(sampled, texture, sampledU0, sampledV0, sampledU1, sampledV1);
            addPages(target, frame, boundsX0, boundsY0, boundsX1, boundsY1);
            if (!zmask)
                addPages(target, depth, boundsX0, boundsY0, boundsX1, boundsY1);
            if (intersects(sampled, target))
            {
                textureIsTarget = true;
                return;
            }
        }
        // The copy has the texels the primitive samples, wherever its wrap
        // mode takes its coordinates (DecodedTextureFor sees to that).
        decodedU0 = decodedV0 = 0;
        if (const DecodedTexture *copy = backend->DecodedTextureFor(*this))
        {
            decodedCopy = const_cast<DecodedTexture *>(copy);
            decodedStride = copy->width;
            decoded = reinterpret_cast<const uint32_t *>(
                reinterpret_cast<uintptr_t>(copy->pixels.data()) -
                (static_cast<uintptr_t>(decodedV0) * static_cast<uintptr_t>(copy->width) + static_cast<uintptr_t>(decodedU0)) * sizeof(uint32_t));
            // The copy ends with its image; nothing the primitive samples
            // is further down.
            highV = std::min(highV, decodedV0 + copy->height - 1);
        }
        if (!decoded && texKind >= TextureKind::Index8)
            clut = backend->ClutSnapshotFor(*this);
    }

    [[gnu::always_inline]] inline uint32_t paletteColor(uint32_t index) const
    {
        return clut ? clut[index] : clutColor(index);
    }

    [[gnu::always_inline]] inline uint32_t clutColor(uint32_t index) const
    {
        GSCpuBackend &b = *backend;
        if (b.m_fastClutStamp[index] != b.m_fastClutKey)
        {
            b.m_fastClut[index] = b.LookupCLUT(*drawState, static_cast<uint8_t>(index), cpsm, csm, csa, texPsm);
            b.m_fastClutStamp[index] = b.m_fastClutKey;
        }
        return b.m_fastClut[index];
    }

    // Straight from VRAM; (u, v) must be inside the texture.
    [[gnu::always_inline]] inline uint32_t fetch(int u, int v) const
    {
        const uint32_t unit = texture.unit(static_cast<uint32_t>(u), static_cast<uint32_t>(v));
        switch (texKind)
        {
        case TextureKind::Direct32:
            return read32(vram, unit);
        case TextureKind::Direct24:
            return applyTexa(texa, texPsm, read32(vram, unit) & 0x00FFFFFFu);
        case TextureKind::Direct16:
            return applyTexa(texa, texPsm, rgba5551To8888(read16(vram, unit)));
        case TextureKind::Index8:
            return paletteColor(vram[unit & kVramMask]);
        case TextureKind::Index8H:
            return paletteColor(vram[(unit * 4u + 3u) & kVramMask]);
        case TextureKind::Index4:
            return paletteColor((vram[(unit >> 1) & kVramMask] >> ((unit & 1u) * 4u)) & 0x0Fu);
        case TextureKind::Index4HL:
            return paletteColor(vram[(unit * 4u + 3u) & kVramMask] & 0x0Fu);
        case TextureKind::Index4HH:
            return paletteColor(vram[(unit * 4u + 3u) & kVramMask] >> 4);
        }
        return 0xFFFF00FFu;
    }

    [[gnu::always_inline]] inline uint32_t texel(int u, int v) const
    {
        // REPEAT is a mask, both clamps are bounds; REGION_REPEAT is rare.
        if (regionRepeat) [[unlikely]]
        {
            u = wrapCoordinate(u, texW, wrapU, minU, maxU);
            v = wrapCoordinate(v, texH, wrapV, minV, maxV);
        }
        else
        {
            u &= maskU;
            v &= maskV;
            u = u < lowU ? lowU : (u > highU ? highU : u);
            v = v < lowV ? lowV : (v > highV ? highV : v);
        }
        if (decoded)
            return decoded[v * decodedStride + u];
        return fetch(u, v);
    }

    // texU/texV are texel coordinates (already divided by Q and scaled).
    [[gnu::always_inline]] inline uint32_t sample(float texU, float texV) const
    {
        if (!linear)
            return texel(static_cast<int>(texU), static_cast<int>(texV));

        const float su = texU - 0.5f;
        const float sv = texV - 0.5f;
        const int u0 = floorToInt(su);
        const int v0 = floorToInt(sv);
        const uint32_t c00 = texel(u0, v0);
        const uint32_t c10 = texel(u0 + 1, v0);
        const uint32_t c01 = texel(u0, v0 + 1);
        const uint32_t c11 = texel(u0 + 1, v0 + 1);
        if (c00 == c10 && c00 == c01 && c00 == c11)
            return c00;
        const uint32_t wx = static_cast<uint32_t>((su - static_cast<float>(u0)) * 256.0f + 0.5f);
        const uint32_t wy = static_cast<uint32_t>((sv - static_cast<float>(v0)) * 256.0f + 0.5f);
        return lerpColor(lerpColor(c00, c10, wx), lerpColor(c01, c11, wx), wy);
    }

    // The TEX0 texture function: vertex colour (r, g, b, a) with a texel.
    [[gnu::always_inline]] inline void combine(uint32_t texelColor, int &r, int &g, int &b, int &a) const
    {
        const int tr = static_cast<int>(texelColor & 0xFFu);
        const int tg = static_cast<int>((texelColor >> 8) & 0xFFu);
        const int tb = static_cast<int>((texelColor >> 16) & 0xFFu);
        const int ta = static_cast<int>(texelColor >> 24);
        const int va = a;
        switch (tfx)
        {
        case 0: // MODULATE
            r = std::min((tr * r) >> 7, 255);
            g = std::min((tg * g) >> 7, 255);
            b = std::min((tb * b) >> 7, 255);
            a = tcc ? std::min((ta * va) >> 7, 255) : va;
            break;
        case 1: // DECAL
            r = tr;
            g = tg;
            b = tb;
            a = tcc ? ta : va;
            break;
        case 2: // HIGHLIGHT
            r = std::min(((tr * r) >> 7) + va, 255);
            g = std::min(((tg * g) >> 7) + va, 255);
            b = std::min(((tb * b) >> 7) + va, 255);
            a = tcc ? std::min(ta + va, 255) : va;
            break;
        default: // HIGHLIGHT2
            r = std::min(((tr * r) >> 7) + va, 255);
            g = std::min(((tg * g) >> 7) + va, 255);
            b = std::min(((tb * b) >> 7) + va, 255);
            a = tcc ? ta : va;
            break;
        }
    }

    // Fog, the tests, blending and the stores: GSCpuBackend::WritePixel for a
    // pixel already known to be inside the scissor rectangle.
    // One scanline of a surface: the page its first column is in and the
    // row of the page table that applies.
    struct Row
    {
        const uint16_t *table;
        uint32_t page;
    };

    [[gnu::always_inline]] inline static Row rowOf(const GSMem::SurfaceLayout &layout, int y)
    {
        const uint32_t uy = static_cast<uint32_t>(y);
        return {layout.table + ((uy & ((1u << layout.pageHeightShift) - 1u)) << layout.pageWidthShift),
                layout.basePage + (uy >> layout.pageHeightShift) * layout.pagesPerRow};
    }

    [[gnu::always_inline]] inline static uint32_t unitIn(const GSMem::SurfaceLayout &layout, const Row &row, int x)
    {
        const uint32_t ux = static_cast<uint32_t>(x);
        return ((row.page + (ux >> layout.pageWidthShift)) << layout.unitsPerPageShift) +
               row.table[ux & ((1u << layout.pageWidthShift) - 1u)];
    }

    // sample() for the pixels of one row of a sprite, when the texels are
    // 32-bit ones read straight from VRAM (no decoded copy) with the linear
    // filter and no REGION_REPEAT: the row's coordinate is one for the whole
    // row, so the two rows of texels it falls between are found once, and a
    // pixel is left with its two columns in each. The texels and the
    // arithmetic are sample()'s, but a texel of no weight is not fetched
    // (lerpColor(a, b, 0) is a, whatever b): a sprite a whole pixel across
    // or down from the frame it reads fetches one texel a pixel, and no
    // pixel of it touches a row or a column it takes nothing from, which is
    // what lets several threads draw it (RasterQueue::sharingOf).
    bool samplesInRows() const
    {
        return linear && !regionRepeat && decoded == nullptr && texKind == TextureKind::Direct32;
    }

    // The two texel rows, or columns, a coordinate falls between, wrapped
    // and clamped as texel() has them, and the weight of the second of 256.
    struct TexelPair
    {
        int first, second;
        uint32_t weight;
    };

    [[gnu::always_inline]] inline TexelPair texelRowsAt(float texV) const
    {
        const float sv = texV - 0.5f;
        const int v0 = floorToInt(sv);
        int upper = v0 & maskV;
        int lower = (v0 + 1) & maskV;
        upper = upper < lowV ? lowV : (upper > highV ? highV : upper);
        lower = lower < lowV ? lowV : (lower > highV ? highV : lower);
        return {upper, lower, static_cast<uint32_t>((sv - static_cast<float>(v0)) * 256.0f + 0.5f)};
    }

    [[gnu::always_inline]] inline TexelPair texelColumnsAt(float texU) const
    {
        const float su = texU - 0.5f;
        const int u0 = floorToInt(su);
        int left = u0 & maskU;
        int right = (u0 + 1) & maskU;
        left = left < lowU ? lowU : (left > highU ? highU : left);
        right = right < lowU ? lowU : (right > highU ? highU : right);
        return {left, right, static_cast<uint32_t>((su - static_cast<float>(u0)) * 256.0f + 0.5f)};
    }

    struct TexelRows
    {
        Row upper, lower; // texel rows v0 and v0 + 1, wrapped as texel() wraps them
        uint32_t wy;      // the weight of the lower one, of 256
    };

    [[gnu::always_inline]] inline TexelRows texelRows(float texV) const
    {
        const TexelPair at = texelRowsAt(texV);
        return {rowOf(texture, at.first), rowOf(texture, at.second), at.weight};
    }

    [[gnu::always_inline]] inline uint32_t sampleInRows(float texU, const TexelRows &rows) const
    {
        // The returns before a second column or a second row is fetched are
        // what lets a sprite be shared among threads (RasterQueue::sharingOf):
        // fetched first and tested after, the values and every one-thread
        // test would be the same, and it would race.
        const TexelPair at = texelColumnsAt(texU);
        const uint32_t wx = at.weight;
        const uint32_t c00 = read32(vram, unitIn(texture, rows.upper, at.first));
        if (wx == 0u)
        {
            if (rows.wy == 0u)
                return c00;
            return lerpColor(c00, read32(vram, unitIn(texture, rows.lower, at.first)), rows.wy);
        }
        const uint32_t c10 = read32(vram, unitIn(texture, rows.upper, at.second));
        if (rows.wy == 0u)
            return lerpColor(c00, c10, wx);
        const uint32_t c01 = read32(vram, unitIn(texture, rows.lower, at.first));
        const uint32_t c11 = read32(vram, unitIn(texture, rows.lower, at.second));
        if (c00 == c10 && c00 == c01 && c00 == c11)
            return c00;
        return lerpColor(lerpColor(c00, c10, wx), lerpColor(c01, c11, wx), rows.wy);
    }

    // What write() does without choosing: every pixel blended into a 32-bit
    // frame in VRAM and tested against a depth it does not store, MODULATE,
    // with no fog, alpha test, destination alpha test or mask in the way.
    // The state of a blur of the frame into itself.
    bool blendsTestedInto32() const
    {
        return target == vram && targetMask == kVramMask && frameKind == FrameKind::C32 && !fge && !alphaTest && !date &&
               fbmsk == 0u && abe && !pabe && ztst >= 2u && zmask && tfx == 0u;
    }

    [[gnu::always_inline]] inline void write(int x, const Row &frameRow, const Row &depthRow, uint32_t z, int r, int g, int b, int a, int fog) const
    {
        if (fge)
        {
            const int inverse = 255 - fog;
            r = ((fog * r) >> 8) + ((inverse * fogR) >> 8);
            g = ((fog * g) >> 8) + ((inverse * fogG) >> 8);
            b = ((fog * b) >> 8) + ((inverse * fogB) >> 8);
        }

        bool writeRgb = true, writeAlpha = true, writeDepth = true;
        if (alphaTest)
        {
            bool pass = true;
            switch (atst)
            {
            case 0: pass = false; break;
            case 1: pass = true; break;
            case 2: pass = a < aref; break;
            case 3: pass = a <= aref; break;
            case 4: pass = a == aref; break;
            case 5: pass = a >= aref; break;
            case 6: pass = a > aref; break;
            default: pass = a != aref; break;
            }
            if (!pass)
            {
                switch (afail)
                {
                case 1: // FB_ONLY
                    writeDepth = false;
                    break;
                case 2: // ZB_ONLY
                    writeRgb = writeAlpha = false;
                    break;
                case 3: // RGB_ONLY (only distinct for RGBA32)
                    writeDepth = false;
                    writeAlpha = framePsm != GS_PSM_CT32;
                    break;
                default: // KEEP
                    return;
                }
            }
        }

        const bool writesFrame = writeRgb || writeAlpha;
        const bool preserveAlpha = writeRgb && !writeAlpha && framePsm == GS_PSM_CT32;
        const uint32_t frameUnit = unitIn(frame, frameRow, x);

        uint32_t rawFrame = 0u;
        uint32_t frameRgba = 0u;
        if (date || (writesFrame && (fbmsk != 0u || abe || preserveAlpha)))
        {
            switch (frameKind)
            {
            case FrameKind::C32:
                rawFrame = tread32(frameUnit);
                frameRgba = rawFrame;
                break;
            case FrameKind::C24:
                rawFrame = tread32(frameUnit) & 0x00FFFFFFu;
                frameRgba = rawFrame | 0x80000000u; // the GS supplies 0x80 as destination alpha
                break;
            case FrameKind::C16:
                rawFrame = tread16(frameUnit);
                frameRgba = rgba5551To8888(rawFrame);
                break;
            }
        }

        if (date)
        {
            switch (frameKind)
            {
            case FrameKind::C32:
                if ((((rawFrame >> 31) & 1u) != 0u) != datm)
                    return;
                break;
            case FrameKind::C16:
                if ((((rawFrame >> 15) & 1u) != 0u) != datm)
                    return;
                break;
            case FrameKind::C24:
                break;
            }
        }

        uint32_t depthUnit = 0u;
        if (ztst >= 2u || (writeDepth && !zmask))
            depthUnit = unitIn(depth, depthRow, x);

        if (ztst == 0u)
            return;
        if (ztst >= 2u)
        {
            uint32_t stored = 0u;
            switch (depthKind)
            {
            case DepthKind::Z32:
                stored = tread32(depthUnit);
                break;
            case DepthKind::Z24:
                stored = tread32(depthUnit) & 0x00FFFFFFu;
                break;
            case DepthKind::Z16:
                stored = tread16(depthUnit);
                break;
            }
            if (ztst == 2u ? z < stored : z <= stored)
                return;
        }

        if (writesFrame)
        {
            if (abe && !(pabe && (a & 0x80) == 0))
            {
                const int dr = static_cast<int>(frameRgba & 0xFFu);
                const int dg = static_cast<int>((frameRgba >> 8) & 0xFFu);
                const int db = static_cast<int>((frameRgba >> 16) & 0xFFu);
                const int da = static_cast<int>(frameRgba >> 24);
                const int alpha = csel == 0 ? a : (csel == 1 ? da : fix);
                // ((A - B) * alpha >> 7) + D with A, B, D each source, destination
                // or zero: the selectors are masks, set up once.
                auto blend = [&](int source, int dest)
                {
                    const int difference = ((source & maskAS) | (dest & maskAD)) - ((source & maskBS) | (dest & maskBD));
                    return clampU8(((difference * alpha) >> 7) + ((source & maskDS) | (dest & maskDD)));
                };
                r = blend(r, dr);
                g = blend(g, dg);
                b = blend(b, db);
            }

            if (writeAlpha && fba && framePsm != GS_PSM_CT24)
                a |= 0x80;

            uint32_t pixel = static_cast<uint32_t>(r & 0xFF) | (static_cast<uint32_t>(g & 0xFF) << 8) |
                             (static_cast<uint32_t>(b & 0xFF) << 16) | (static_cast<uint32_t>(a & 0xFF) << 24);
            if (fbmsk != 0u)
                pixel = (pixel & ~fbmsk) | (frameRgba & fbmsk);
            if (preserveAlpha)
                pixel = (pixel & 0x00FFFFFFu) | (frameRgba & 0xFF000000u);

            switch (frameKind)
            {
            case FrameKind::C32:
                twrite32(frameUnit, pixel);
                break;
            case FrameKind::C24:
                twrite32(frameUnit, (tread32(frameUnit) & 0xFF000000u) | (pixel & 0x00FFFFFFu));
                break;
            case FrameKind::C16:
                twrite16(frameUnit, rgba8888To5551(pixel));
                break;
            }
        }

        if (writeDepth && !zmask)
        {
            switch (depthKind)
            {
            case DepthKind::Z32:
                twrite32(depthUnit, z);
                break;
            case DepthKind::Z24:
                twrite32(depthUnit, (tread32(depthUnit) & 0xFF000000u) | (z & 0x00FFFFFFu));
                break;
            case DepthKind::Z16:
                twrite16(depthUnit, z);
                break;
            }
        }
    }

    // write() for the first `count` lanes of a block starting at column x0,
    // sampling and applying the texture first.
    void shade(const PixelBlock &in, int x0, int count, const Row &frameRow, const Row &depthRow) const;

    const GSDrawState *drawState = nullptr;
};

[[gnu::noinline]] bool GSCpuBackend::FastPipeline::setup(GSCpuBackend &owner, const GSDrawState &state)
{
    const GSContext &ctx = state.context;
    backend = &owner;
    drawState = &state;
    vram = owner.m_vram;
    target = owner.m_vram;
    targetMask = kVramMask;

    framePsm = ctx.frame.psm;
    switch (ctx.frame.psm)
    {
    case GS_PSM_CT32:
        frameKind = FrameKind::C32;
        break;
    case GS_PSM_CT24:
        frameKind = FrameKind::C24;
        break;
    case GS_PSM_CT16:
    case GS_PSM_CT16S:
        frameKind = FrameKind::C16;
        break;
    default:
        return false;
    }
    switch (ctx.zbuf.psm)
    {
    case GS_PSM_Z32:
        depthKind = DepthKind::Z32;
        break;
    case GS_PSM_Z24:
        depthKind = DepthKind::Z24;
        break;
    case GS_PSM_Z16:
    case GS_PSM_Z16S:
        depthKind = DepthKind::Z16;
        break;
    default:
        return false;
    }

    const uint32_t fbw = std::max<uint32_t>(ctx.frame.fbw, 1u);
    frame = GSMem::LayoutOf(ctx.frame.psm, framePageBaseToBlock(ctx.frame.fbp), fbw);
    depth = GSMem::LayoutOf(ctx.zbuf.psm, framePageBaseToBlock(ctx.zbuf.zbp), fbw);
    if (!frame.table || !depth.table)
        return false;

    fbmsk = ctx.frame.fbmsk;
    zmask = ctx.zbuf.zmask;
    scissorX0 = ctx.scissor.x0;
    scissorX1 = ctx.scissor.x1;
    scissorY0 = ctx.scissor.y0;
    scissorY1 = ctx.scissor.y1;

    alphaTest = (ctx.test & 0x1u) != 0u;
    atst = static_cast<uint8_t>((ctx.test >> 1) & 0x7u);
    aref = static_cast<uint8_t>((ctx.test >> 4) & 0xFFu);
    afail = static_cast<uint8_t>((ctx.test >> 12) & 0x3u);
    date = ((ctx.test >> 14) & 0x1u) != 0u && frameKind != FrameKind::C24;
    datm = ((ctx.test >> 15) & 0x1u) != 0u;
    ztst = static_cast<uint8_t>((ctx.test >> 17) & 0x3u);

    abe = state.prim.abe;
    pabe = state.pabe;
    asel = static_cast<uint8_t>(ctx.alpha & 3u);
    bsel = static_cast<uint8_t>((ctx.alpha >> 2) & 3u);
    csel = static_cast<uint8_t>((ctx.alpha >> 4) & 3u);
    dsel = static_cast<uint8_t>((ctx.alpha >> 6) & 3u);
    fix = static_cast<uint8_t>((ctx.alpha >> 32) & 0xFFu);
    maskAS = asel == 0u ? -1 : 0;
    maskAD = asel == 1u ? -1 : 0;
    maskBS = bsel == 0u ? -1 : 0;
    maskBD = bsel == 1u ? -1 : 0;
    maskDS = dsel == 0u ? -1 : 0;
    maskDD = dsel == 1u ? -1 : 0;
    fba = (ctx.fba & 0x1ull) != 0ull;

    fge = state.prim.fge;
    fogR = state.fogR;
    fogG = state.fogG;
    fogB = state.fogB;

    tme = state.prim.tme;
    if (!tme)
        return true;

    const GSTex0Reg &tex = ctx.tex0;
    switch (tex.psm)
    {
    case GS_PSM_CT32:
    case GS_PSM_Z32:
        texKind = TextureKind::Direct32;
        break;
    case GS_PSM_CT24:
    case GS_PSM_Z24:
        texKind = TextureKind::Direct24;
        break;
    case GS_PSM_CT16:
    case GS_PSM_CT16S:
    case GS_PSM_Z16:
    case GS_PSM_Z16S:
        texKind = TextureKind::Direct16;
        break;
    case GS_PSM_T8:
        texKind = TextureKind::Index8;
        break;
    case GS_PSM_T8H:
        texKind = TextureKind::Index8H;
        break;
    case GS_PSM_T4:
        texKind = TextureKind::Index4;
        break;
    case GS_PSM_T4HL:
        texKind = TextureKind::Index4HL;
        break;
    case GS_PSM_T4HH:
        texKind = TextureKind::Index4HH;
        break;
    default:
        return false;
    }
    texture = GSMem::LayoutOf(tex.psm, tex.tbp0, tex.tbw);
    if (!texture.table)
        return false;

    fst = state.prim.fst;
    linear = state.linearFilter;
    tfx = tex.tfx & 3u;
    tcc = tex.tcc != 0u;
    texPsm = tex.psm;
    texa = state.texa;
    texW = state.textureWidth;
    texH = state.textureHeight;
    wrapU = static_cast<uint8_t>(ctx.clamp & 0x3u);
    wrapV = static_cast<uint8_t>((ctx.clamp >> 2) & 0x3u);
    minU = static_cast<int>((ctx.clamp >> 4) & 0x3FFu);
    maxU = static_cast<int>((ctx.clamp >> 14) & 0x3FFu);
    minV = static_cast<int>((ctx.clamp >> 24) & 0x3FFu);
    maxV = static_cast<int>((ctx.clamp >> 34) & 0x3FFu);
    cpsm = tex.cpsm;
    csm = tex.csm;
    csa = tex.csa;
    tbp0 = tex.tbp0;
    tbw = tex.tbw;

    regionRepeat = wrapU == 3u || wrapV == 3u;
    auto wrapAs = [](uint8_t mode, int size, int regionMin, int regionMax, int &mask, int &low, int &high)
    {
        mask = mode == 0u ? size - 1 : -1;
        low = mode == 2u ? regionMin : 0;
        high = mode == 2u ? regionMax : size - 1;
    };
    wrapAs(wrapU, texW, minU, maxU, maskU, lowU, highU);
    wrapAs(wrapV, texH, minV, maxV, maskV, lowV, highV);

    if (texKind >= TextureKind::Index8)
    {
        // Converted CLUT entries stay valid until the CLUT is reloaded or the
        // conversion (format, offset, TEXA) changes.
        const uint64_t conversion = static_cast<uint64_t>(cpsm) | (static_cast<uint64_t>(csm) << 8) |
                                    (static_cast<uint64_t>(csa) << 16) | (static_cast<uint64_t>(texPsm) << 24) |
                                    (static_cast<uint64_t>(texa.ta0) << 32) | (static_cast<uint64_t>(texa.ta1) << 40) |
                                    (static_cast<uint64_t>(texa.aem ? 1u : 0u) << 48);
        if (owner.m_fastClutConversion != conversion || owner.m_fastClutLoad != owner.m_clutLoads)
        {
            owner.m_fastClutConversion = conversion;
            owner.m_fastClutLoad = owner.m_clutLoads;
            if (++owner.m_fastClutKey == 0u)
            {
                owner.m_fastClutStamp.fill(0u);
                owner.m_fastClutKey = 1u;
            }
        }
    }

    return true;
}

// The stages are the ones sample(), combine() and write() go through for one
// pixel, in the same order and with the same arithmetic, so a lane comes out
// exactly as that pixel would.
[[gnu::noinline]] void GSCpuBackend::FastPipeline::shade(const PixelBlock &in, int x0, int count, const Row &frameRow,
                                                         const Row &depthRow) const
{
    constexpr int N = kLanes;
    if (ztst == 0u)
        return;

    int32_t r[N], g[N], b[N], a[N];
    for (int i = 0; i < N; ++i)
    {
        r[i] = in.r[i];
        g[i] = in.g[i];
        b[i] = in.b[i];
        a[i] = in.a[i];
    }

    if (tme)
    {
        uint32_t texels[N];
        const uint32_t *const pixels = decoded;
        const int width = decodedStride;
        auto wrap = [&](int32_t *u, int32_t *v)
        {
            if (regionRepeat) [[unlikely]]
            {
                for (int i = 0; i < N; ++i)
                {
                    u[i] = wrapCoordinate(u[i], texW, wrapU, minU, maxU);
                    v[i] = wrapCoordinate(v[i], texH, wrapV, minV, maxV);
                }
                return;
            }
            const int mu = maskU, mv = maskV, lu = lowU, hu = highU, lv = lowV, hv = highV;
            for (int i = 0; i < N; ++i)
            {
                const int cu = u[i] & mu;
                const int cv = v[i] & mv;
                u[i] = cu < lu ? lu : (cu > hu ? hu : cu);
                v[i] = cv < lv ? lv : (cv > hv ? hv : cv);
            }
        };

        if (!linear)
        {
            int32_t u[N], v[N];
            for (int i = 0; i < N; ++i)
            {
                u[i] = static_cast<int>(in.texU[i]);
                v[i] = static_cast<int>(in.texV[i]);
            }
            wrap(u, v);
            if (pixels)
            {
                for (int i = 0; i < N; ++i)
                    texels[i] = pixels[v[i] * width + u[i]];
            }
            else
            {
                for (int i = 0; i < N; ++i)
                    texels[i] = fetch(u[i], v[i]);
            }
        }
        else
        {
            int32_t u0[N], v0[N], u1[N], v1[N];
            uint32_t wx[N], wy[N];
            for (int i = 0; i < N; ++i)
            {
                const float su = in.texU[i] - 0.5f;
                const float sv = in.texV[i] - 0.5f;
                const int iu = floorToInt(su);
                const int iv = floorToInt(sv);
                wx[i] = static_cast<uint32_t>((su - static_cast<float>(iu)) * 256.0f + 0.5f);
                wy[i] = static_cast<uint32_t>((sv - static_cast<float>(iv)) * 256.0f + 0.5f);
                u0[i] = iu;
                v0[i] = iv;
                u1[i] = iu + 1;
                v1[i] = iv + 1;
            }
            wrap(u0, v0);
            wrap(u1, v1);
            uint32_t c00[N], c10[N], c01[N], c11[N];
            if (pixels)
            {
                for (int i = 0; i < N; ++i)
                {
                    const uint32_t *const top = pixels + v0[i] * width;
                    const uint32_t *const bottom = pixels + v1[i] * width;
                    c00[i] = top[u0[i]];
                    c10[i] = top[u1[i]];
                    c01[i] = bottom[u0[i]];
                    c11[i] = bottom[u1[i]];
                }
            }
            else
            {
                for (int i = 0; i < N; ++i)
                {
                    c00[i] = fetch(u0[i], v0[i]);
                    c10[i] = fetch(u1[i], v0[i]);
                    c01[i] = fetch(u0[i], v1[i]);
                    c11[i] = fetch(u1[i], v1[i]);
                }
            }
            for (int i = 0; i < N; ++i)
                texels[i] = lerpColor(lerpColor(c00[i], c10[i], wx[i]), lerpColor(c01[i], c11[i], wx[i]), wy[i]);
        }

        // The texture function.
        int32_t tr[N], tg[N], tb[N], ta[N];
        for (int i = 0; i < N; ++i)
        {
            tr[i] = static_cast<int32_t>(texels[i] & 0xFFu);
            tg[i] = static_cast<int32_t>((texels[i] >> 8) & 0xFFu);
            tb[i] = static_cast<int32_t>((texels[i] >> 16) & 0xFFu);
            ta[i] = static_cast<int32_t>(texels[i] >> 24);
        }
        switch (tfx)
        {
        case 0: // MODULATE
            for (int i = 0; i < N; ++i)
            {
                r[i] = std::min((tr[i] * r[i]) >> 7, 255);
                g[i] = std::min((tg[i] * g[i]) >> 7, 255);
                b[i] = std::min((tb[i] * b[i]) >> 7, 255);
            }
            if (tcc)
                for (int i = 0; i < N; ++i)
                    a[i] = std::min((ta[i] * a[i]) >> 7, 255);
            break;
        case 1: // DECAL
            for (int i = 0; i < N; ++i)
            {
                r[i] = tr[i];
                g[i] = tg[i];
                b[i] = tb[i];
            }
            if (tcc)
                for (int i = 0; i < N; ++i)
                    a[i] = ta[i];
            break;
        default: // HIGHLIGHT, HIGHLIGHT2
            for (int i = 0; i < N; ++i)
            {
                r[i] = std::min(((tr[i] * r[i]) >> 7) + a[i], 255);
                g[i] = std::min(((tg[i] * g[i]) >> 7) + a[i], 255);
                b[i] = std::min(((tb[i] * b[i]) >> 7) + a[i], 255);
            }
            if (tcc)
            {
                if (tfx == 2u)
                    for (int i = 0; i < N; ++i)
                        a[i] = std::min(ta[i] + a[i], 255);
                else
                    for (int i = 0; i < N; ++i)
                        a[i] = ta[i];
            }
            break;
        }
    }

    if (fge)
    {
        const int fr = fogR, fg = fogG, fb = fogB;
        for (int i = 0; i < N; ++i)
        {
            const int fog = in.fog[i];
            const int inverse = 255 - fog;
            r[i] = ((fog * r[i]) >> 8) + ((inverse * fr) >> 8);
            g[i] = ((fog * g[i]) >> 8) + ((inverse * fg) >> 8);
            b[i] = ((fog * b[i]) >> 8) + ((inverse * fb) >> 8);
        }
    }

    // Which lanes store to the frame and to the depth buffer, and which of
    // those keep the alpha that is there.
    int32_t frameMask[N], depthMask[N];
    uint32_t keep[N];
    for (int i = 0; i < N; ++i)
    {
        frameMask[i] = i < count ? -1 : 0;
        depthMask[i] = frameMask[i];
        keep[i] = fbmsk;
    }

    bool keepsAlpha = false;
    if (alphaTest && atst != 1u)
    {
        int32_t pass[N];
        const int ref = aref;
        switch (atst)
        {
        case 0:
            for (int i = 0; i < N; ++i)
                pass[i] = 0;
            break;
        case 2:
            for (int i = 0; i < N; ++i)
                pass[i] = a[i] < ref ? -1 : 0;
            break;
        case 3:
            for (int i = 0; i < N; ++i)
                pass[i] = a[i] <= ref ? -1 : 0;
            break;
        case 4:
            for (int i = 0; i < N; ++i)
                pass[i] = a[i] == ref ? -1 : 0;
            break;
        case 5:
            for (int i = 0; i < N; ++i)
                pass[i] = a[i] >= ref ? -1 : 0;
            break;
        case 6:
            for (int i = 0; i < N; ++i)
                pass[i] = a[i] > ref ? -1 : 0;
            break;
        default:
            for (int i = 0; i < N; ++i)
                pass[i] = a[i] != ref ? -1 : 0;
            break;
        }
        switch (afail)
        {
        case 1: // FB_ONLY
            for (int i = 0; i < N; ++i)
                depthMask[i] &= pass[i];
            break;
        case 2: // ZB_ONLY
            for (int i = 0; i < N; ++i)
                frameMask[i] &= pass[i];
            break;
        case 3: // RGB_ONLY (only distinct for RGBA32)
            keepsAlpha = framePsm == GS_PSM_CT32;
            for (int i = 0; i < N; ++i)
            {
                depthMask[i] &= pass[i];
                if (keepsAlpha)
                    keep[i] |= ~static_cast<uint32_t>(pass[i]) & 0xFF000000u;
            }
            break;
        default: // KEEP
            for (int i = 0; i < N; ++i)
            {
                frameMask[i] &= pass[i];
                depthMask[i] &= pass[i];
            }
            break;
        }
    }

    uint32_t frameUnit[N];
    for (int i = 0; i < N; ++i)
        frameUnit[i] = unitIn(frame, frameRow, x0 + i);

    uint32_t dest[N];
    if (date || fbmsk != 0u || abe || keepsAlpha)
    {
        switch (frameKind)
        {
        case FrameKind::C32:
            for (int i = 0; i < N; ++i)
                dest[i] = tread32(frameUnit[i]);
            break;
        case FrameKind::C24:
            for (int i = 0; i < N; ++i)
                dest[i] = (tread32(frameUnit[i]) & 0x00FFFFFFu) | 0x80000000u; // the GS supplies 0x80 as destination alpha
            break;
        case FrameKind::C16:
            for (int i = 0; i < N; ++i)
                dest[i] = rgba5551To8888(tread16(frameUnit[i]));
            break;
        }
    }
    else
    {
        for (int i = 0; i < N; ++i)
            dest[i] = 0u;
    }

    if (date)
    {
        const uint32_t wanted = datm ? 1u : 0u;
        for (int i = 0; i < N; ++i)
        {
            const int32_t pass = (dest[i] >> 31) == wanted ? -1 : 0;
            frameMask[i] &= pass;
            depthMask[i] &= pass;
        }
    }

    const bool storesDepth = !zmask;
    uint32_t depthUnit[N];
    if (ztst >= 2u || storesDepth)
    {
        for (int i = 0; i < N; ++i)
            depthUnit[i] = unitIn(depth, depthRow, x0 + i);
    }
    if (ztst >= 2u)
    {
        uint32_t stored[N];
        switch (depthKind)
        {
        case DepthKind::Z32:
            for (int i = 0; i < N; ++i)
                stored[i] = tread32(depthUnit[i]);
            break;
        case DepthKind::Z24:
            for (int i = 0; i < N; ++i)
                stored[i] = tread32(depthUnit[i]) & 0x00FFFFFFu;
            break;
        case DepthKind::Z16:
            for (int i = 0; i < N; ++i)
                stored[i] = tread16(depthUnit[i]);
            break;
        }
        if (ztst == 2u)
        {
            for (int i = 0; i < N; ++i)
            {
                const int32_t pass = in.z[i] >= stored[i] ? -1 : 0;
                frameMask[i] &= pass;
                depthMask[i] &= pass;
            }
        }
        else
        {
            for (int i = 0; i < N; ++i)
            {
                const int32_t pass = in.z[i] > stored[i] ? -1 : 0;
                frameMask[i] &= pass;
                depthMask[i] &= pass;
            }
        }
    }

    int32_t any = 0;
    for (int i = 0; i < N; ++i)
        any |= frameMask[i] | (storesDepth ? depthMask[i] : 0);
    if (any == 0)
        return;

    if (abe)
    {
        const int alphaSource = csel == 0u ? -1 : 0;
        const int alphaDest = csel == 1u ? -1 : 0;
        const int alphaFixed = csel >= 2u ? fix : 0;
        const int as = maskAS, ad = maskAD, bs = maskBS, bd = maskBD, ds = maskDS, dd = maskDD;
        const int perPixel = pabe ? -1 : 0;
        for (int i = 0; i < N; ++i)
        {
            const int dr = static_cast<int>(dest[i] & 0xFFu);
            const int dg = static_cast<int>((dest[i] >> 8) & 0xFFu);
            const int db = static_cast<int>((dest[i] >> 16) & 0xFFu);
            const int da = static_cast<int>(dest[i] >> 24);
            const int alpha = (a[i] & alphaSource) | (da & alphaDest) | alphaFixed;
            // ((A - B) * alpha >> 7) + D with A, B, D each source, destination or zero.
            const int br = (((((r[i] & as) | (dr & ad)) - ((r[i] & bs) | (dr & bd))) * alpha) >> 7) + ((r[i] & ds) | (dr & dd));
            const int bg = (((((g[i] & as) | (dg & ad)) - ((g[i] & bs) | (dg & bd))) * alpha) >> 7) + ((g[i] & ds) | (dg & dd));
            const int bb = (((((b[i] & as) | (db & ad)) - ((b[i] & bs) | (db & bd))) * alpha) >> 7) + ((b[i] & ds) | (db & dd));
            // PABE blends only pixels whose alpha has its top bit set.
            const int blended = ((a[i] & 0x80) != 0 ? -1 : 0) | ~perPixel;
            r[i] = (std::min(std::max(br, 0), 255) & blended) | (r[i] & ~blended);
            g[i] = (std::min(std::max(bg, 0), 255) & blended) | (g[i] & ~blended);
            b[i] = (std::min(std::max(bb, 0), 255) & blended) | (b[i] & ~blended);
        }
    }

    uint32_t pixel[N];
    const int alphaOr = (fba && framePsm != GS_PSM_CT24) ? 0x80 : 0;
    for (int i = 0; i < N; ++i)
    {
        const uint32_t packed = static_cast<uint32_t>(r[i] & 0xFF) | (static_cast<uint32_t>(g[i] & 0xFF) << 8) |
                                (static_cast<uint32_t>(b[i] & 0xFF) << 16) | (static_cast<uint32_t>((a[i] | alphaOr) & 0xFF) << 24);
        pixel[i] = (packed & ~keep[i]) | (dest[i] & keep[i]);
    }

    switch (frameKind)
    {
    case FrameKind::C32:
        for (int i = 0; i < count; ++i)
            if (frameMask[i])
                twrite32(frameUnit[i], pixel[i]);
        break;
    case FrameKind::C24:
        for (int i = 0; i < count; ++i)
            if (frameMask[i])
                twrite32(frameUnit[i], (tread32(frameUnit[i]) & 0xFF000000u) | (pixel[i] & 0x00FFFFFFu));
        break;
    case FrameKind::C16:
        for (int i = 0; i < count; ++i)
            if (frameMask[i])
                twrite16(frameUnit[i], rgba8888To5551(pixel[i]));
        break;
    }

    if (storesDepth)
    {
        switch (depthKind)
        {
        case DepthKind::Z32:
            for (int i = 0; i < count; ++i)
                if (depthMask[i])
                    twrite32(depthUnit[i], in.z[i]);
            break;
        case DepthKind::Z24:
            for (int i = 0; i < count; ++i)
                if (depthMask[i])
                    twrite32(depthUnit[i], (tread32(depthUnit[i]) & 0xFF000000u) | (in.z[i] & 0x00FFFFFFu));
            break;
        case DepthKind::Z16:
            for (int i = 0; i < count; ++i)
                if (depthMask[i])
                    twrite16(depthUnit[i], in.z[i]);
            break;
        }
    }
}

// What turns a texture's stored texels into colours: the CLUT entries it can
// reach (as raw words) and TEXA.
uint64_t GSCpuBackend::ConversionKey(const FastPipeline &p)
{
    uint64_t conversion = 0x243F6A8885A308D3ull;
    if (p.texKind >= TextureKind::Index8)
    {
        const bool fourBit = p.texKind >= TextureKind::Index4;
        const bool sixteenBit = p.cpsm == GS_PSM_CT16 || p.cpsm == GS_PSM_CT16S;
        uint64_t clutHash = (static_cast<uint64_t>(p.cpsm) << 16) | (static_cast<uint64_t>(p.csm) << 8) | p.csa | (fourBit ? 1ull << 32 : 0ull);
        if (fourBit)
        {
            const uint32_t base = (static_cast<uint32_t>(p.csa) & (sixteenBit ? 0x1Fu : 0x0Fu)) << 4;
            clutHash = hashBytes(reinterpret_cast<const uint8_t *>(m_clut.data() + (base & 0x1F0u)), 16u * sizeof(uint16_t), clutHash);
            if (!sixteenBit)
                clutHash = hashBytes(reinterpret_cast<const uint8_t *>(m_clut.data() + 256u + (base & 0xF0u)), 16u * sizeof(uint16_t), clutHash);
        }
        else
        {
            if (m_clutHashLoad != m_clutLoads)
            {
                m_clutHash = hashBytes(reinterpret_cast<const uint8_t *>(m_clut.data()), m_clut.size() * sizeof(uint16_t), 0x13198A2E03707344ull);
                m_clutHashLoad = m_clutLoads;
            }
            clutHash = mixKey(clutHash, m_clutHash);
        }
        conversion = mixKey(conversion, clutHash);
    }
    if (p.texKind != TextureKind::Direct32)
    {
        conversion = mixKey(conversion, (static_cast<uint64_t>(p.texa.ta0) << 16) | (static_cast<uint64_t>(p.texa.ta1) << 8) | (p.texa.aem ? 1u : 0u));
    }
    return conversion;
}

// The CLUT as an indexed texture's texels see it, converted to RGBA once and
// never changed afterwards: what a primitive needs to sample such a texture
// from VRAM on another thread, later, whatever the CLUT holds by then.
const uint32_t *GSCpuBackend::ClutSnapshotFor(FastPipeline &p)
{
    const uint64_t key = ConversionKey(p);
    const auto found = m_clutSnapshots.find(key);
    if (found != m_clutSnapshots.end())
        return found->second->data();
    if (m_clutSnapshots.size() >= 2048u)
    {
        // Queued primitives point into them.
        FlushPrimitives();
        m_clutSnapshots.clear();
    }
    auto table = std::make_unique<std::array<uint32_t, 256>>();
    table->fill(0u);
    const uint32_t count = p.texKind >= TextureKind::Index4 ? 16u : 256u;
    for (uint32_t index = 0; index < count; ++index)
        (*table)[index] = LookupCLUT(*p.drawState, static_cast<uint8_t>(index), p.cpsm, p.csm, p.csa, p.texPsm);
    const uint32_t *data = table->data();
    m_clutSnapshots.emplace(key, std::move(table));
    return data;
}

// A decoded RGBA copy of the texture, if it is exactly the image one transfer
// wrote and still there. Such a texture is known by the hash of that image:
// the same image sent again, anywhere, is the same copy, nothing is read back
// from VRAM to tell, and the copy never changes. A texture that is not one
// image may still be nothing but uploaded images (DecodedFromBlocks).
// Anything else (something that was drawn, an image stored in pieces) is
// sampled from VRAM as the primitive is drawn.
[[gnu::noinline]] const GSCpuBackend::DecodedTexture *GSCpuBackend::DecodedTextureFor(FastPipeline &p)
{
    static const bool wantStats = []
    {
        const char *value = std::getenv("PS2X_GS_STATS");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }();
    static uint64_t statLookups = 0, statCopies = 0, statDecodes = 0, statNoRecord = 0, statOutside = 0, statStale = 0;
    static uint64_t statBlocks = 0, statBlockDecodes = 0, statRemembered = 0;
    if (wantStats && ++statLookups % 2000000u == 0u)
        std::fprintf(stderr, "[gs-textures] %llu lookups: %llu from a copy of the uploaded image (%llu decoded), %llu from a copy of uploaded blocks (%llu decoded); from VRAM: %llu not uploaded as such, %llu reach beyond the image, %llu overwritten since; %zu copies, %llu MB; %llu of the copies were the texture of one of the last few primitives\n",
                     (unsigned long long)statLookups, (unsigned long long)statCopies, (unsigned long long)statDecodes,
                     (unsigned long long)statBlocks, (unsigned long long)statBlockDecodes,
                     (unsigned long long)statNoRecord, (unsigned long long)statOutside, (unsigned long long)statStale,
                     m_decodedTextures.size(), (unsigned long long)(m_decodedBytes >> 20), (unsigned long long)statRemembered);
    // The texture of one of the last few primitives, with nothing written to
    // it since, and this one samples inside the copy that one found: the
    // same copy.
    const uint64_t viewId = (static_cast<uint64_t>(p.tbp0) << 40) | (static_cast<uint64_t>(p.tbw) << 32) |
                            (static_cast<uint64_t>(p.texPsm) << 24) | (static_cast<uint64_t>(p.texW) << 12) | static_cast<uint64_t>(p.texH);
    const uint64_t conversion = ConversionKey(p);
    for (const LastTexture &last : m_lastTextures)
    {
        if (last.copy != nullptr && last.view == viewId && last.conversion == conversion && last.epoch == m_watchEpoch &&
            last.forgotten == m_copiesForgotten && p.sampledU0 >= last.u0 && p.sampledV0 >= last.v0 && p.sampledU1 <= last.u1 &&
            p.sampledV1 <= last.v1)
        {
            last.copy->lastUsed = ++m_decodedUseClock;
            p.decodedU0 = last.originU;
            p.decodedV0 = last.originV;
            ++(last.blocks ? statBlocks : statCopies);
            ++statRemembered;
            return last.copy;
        }
    }
    const auto remember = [&](const DecodedTexture *copy, int u0, int v0, int u1, int v1, int originU, int originV, bool blocks)
    {
        LastTexture &last = m_lastTextures[m_lastTextureNext++ % m_lastTextures.size()];
        last.view = viewId;
        last.conversion = conversion;
        last.epoch = m_watchEpoch;
        last.forgotten = m_copiesForgotten;
        last.copy = const_cast<DecodedTexture *>(copy);
        last.u0 = u0;
        last.v0 = v0;
        last.u1 = u1;
        last.v1 = v1;
        last.originU = originU;
        last.originV = originV;
        last.blocks = blocks;
    };
    // Not one image: its blocks may say what it is all the same.
    const auto fromBlocks = [&](uint64_t &otherwise) -> const DecodedTexture *
    {
        bool decodedNow = false;
        const DecodedTexture *copy = DecodedFromBlocks(p, decodedNow);
        if (copy == nullptr)
            ++otherwise;
        else
        {
            ++statBlocks;
            statBlockDecodes += decodedNow ? 1u : 0u;
            remember(copy, p.decodedU0, p.decodedV0, p.decodedU0 + copy->width - 1, p.decodedV0 + copy->height - 1, p.decodedU0,
                     p.decodedV0, true);
        }
        return copy;
    };

    const auto found = m_uploadAt.find((static_cast<uint64_t>(p.tbp0) << 32) | (static_cast<uint64_t>(p.tbw) << 8) | p.texPsm);
    if (found == m_uploadAt.end())
        return fromBlocks(statNoRecord);
    UploadRecord &record = found->second;
    const int imageW = std::min(static_cast<int>((record.rect >> 16) & 0xFFFFu), p.texW);
    const int imageH = std::min(static_cast<int>(record.rect & 0xFFFFu), p.texH);
    if (!(p.sampledU0 >= 0 && p.sampledV0 >= 0 && p.sampledU1 < imageW && p.sampledV1 < imageH))
        return fromBlocks(statOutside);
    // Its blocks are looked at again only after another transfer.
    bool intact = !DrawnSince(p.texture, 0, 0, imageW - 1, imageH - 1, record.serial);
    if (intact && record.checkedUpload != m_lastUploadSerial)
    {
        intact = !UploadedSince(p.texture, 0, 0, imageW - 1, imageH - 1, record.serial);
        if (intact)
            record.checkedUpload = m_lastUploadSerial;
    }
    if (!intact)
        return fromBlocks(statStale);
    WatchPages(p.texture, 0, 0, imageW - 1, imageH - 1);

    ++statCopies;
    uint64_t key = mixKey(conversion, record.hash);
    key = mixKey(key, (static_cast<uint64_t>(p.texPsm) << 48) | (static_cast<uint64_t>(p.texW) << 32) |
                          (static_cast<uint64_t>(imageW) << 16) | static_cast<uint64_t>(imageH));
    const auto [it, inserted] = m_decodedTextures.try_emplace(key);
    DecodedTexture &copy = it->second;
    copy.lastUsed = ++m_decodedUseClock;
    if (inserted)
    {
        ++statDecodes;
        // The image is on its way into VRAM, if it is not there yet.
        FlushPrimitivesTouching(p.texture, 0, 0, imageW - 1, imageH - 1, false, "texture");
        copy.width = p.texW;
        copy.height = imageH;
        copy.pixels.assign(static_cast<size_t>(p.texW) * static_cast<size_t>(imageH), 0u);
        for (int v = 0; v < imageH; ++v)
        {
            uint32_t *out = copy.pixels.data() + static_cast<size_t>(v) * static_cast<size_t>(p.texW);
            for (int u = 0; u < imageW; ++u)
                out[u] = p.fetch(u, v);
        }
        m_decodedBytes += copy.pixels.size() * sizeof(uint32_t);
        ForgetOldDecodedTextures();
    }
    remember(&copy, 0, 0, imageW - 1, imageH - 1, 0, 0, false);
    return &copy;
}

// A decoded copy of a texture that is not one image, when every block of it
// holds uploaded images and nothing drawn: several images side by side, a
// part of a larger one addressed by a base of its own, an image stored as
// one format and looked at as another (a page of 8-bit texels sent as 32-bit
// pixels). What the blocks hold is known by number (MarkUploaded), so the
// copy is found by those numbers and how the texture is looked at, and the
// same images stored again the same way are the same copy without a texel
// being read: a game that swaps whole pages of textures in and out during a
// frame decodes each page once.
//
// The whole texture if it can be: every primitive that samples inside it
// then shares one copy, and the graphics card one texture (a model whose
// triangles had a texture each would be drawn a triangle at a time).
//
// Failing that, the part the primitive samples, chosen so that primitives
// share parts: on each axis the smallest span of a power of two of texels,
// starting at a multiple of its length, that has all the primitive samples
// (never less than a page, never more of the texture's own rectangle than
// there is). That is for a texture said to be 1024 by 1024 of which one
// corner was ever uploaded, an image smaller than the size its texture is
// given, a region that lies beyond the texture's own rectangle; and for a
// texture whose rectangle takes in neighbours that keep being replaced,
// which as a whole would be a new texture every time: one that has been
// decoded whole kMostWholeDecodes times is not decoded whole again.
//
// PS2X_GS_BLOCK_COPIES=0 turns this off, to compare.
const GSCpuBackend::DecodedTexture *GSCpuBackend::DecodedFromBlocks(FastPipeline &p, bool &decodedNow)
{
    static const bool enabled = []
    {
        const char *value = std::getenv("PS2X_GS_BLOCK_COPIES");
        return value == nullptr || value[0] != '0';
    }();
    if (!enabled || !p.texture.table || p.texW <= 0 || p.texH <= 0 || p.sampledU0 < 0 || p.sampledV0 < 0 ||
        p.sampledU1 < p.sampledU0 || p.sampledV1 < p.sampledV0 || p.sampledU1 > 2047 || p.sampledV1 > 2047)
        return nullptr;

    constexpr uint32_t kMostWholeDecodes = 16u;
    if (p.sampledU1 < p.texW && p.sampledV1 < p.texH)
    {
        if (const DecodedTexture *copy = BlocksCopy(p, 0, 0, p.texW - 1, p.texH - 1, decodedNow, kMostWholeDecodes))
            return copy;
    }

    const auto span = [](int first, int last, int size, int page, int &from, int &to)
    {
        int length = last < size ? std::min(page, size) : page;
        while ((first & ~(length - 1)) != (last & ~(length - 1)))
            length <<= 1;
        from = first & ~(length - 1);
        to = from + length - 1;
    };
    int u0 = 0, u1 = 0, v0 = 0, v1 = 0;
    span(p.sampledU0, p.sampledU1, p.texW, 1 << p.texture.pageWidthShift, u0, u1);
    span(p.sampledV0, p.sampledV1, p.texH, 1 << p.texture.pageHeightShift, v0, v1);
    if (u0 == 0 && v0 == 0 && u1 == p.texW - 1 && v1 == p.texH - 1)
        return nullptr; // the whole texture, turned away above
    const DecodedTexture *copy = BlocksCopy(p, u0, v0, u1, v1, decodedNow);
    if (copy != nullptr)
    {
        p.decodedU0 = u0;
        p.decodedV0 = v0;
    }
    return copy;
}

// The copy of those texels of the texture, if their blocks are all known.
// The numbers are put together again only when one of the pages they are in
// has been written since they last were. With `mostDecodes`, no more copies
// than that are ever made of these texels: after that many they are only
// found, not decoded.
const GSCpuBackend::DecodedTexture *GSCpuBackend::BlocksCopy(FastPipeline &p, int x0, int y0, int x1, int y1, bool &decodedNow,
                                                             uint32_t mostDecodes)
{
    constexpr int kMostTexels = 1024 * 1024;
    const int width = x1 - x0 + 1, height = y1 - y0 + 1;
    if (width * height > kMostTexels)
        return nullptr;
    const uint64_t viewKey = mixKey((static_cast<uint64_t>(p.tbp0) << 32) | (static_cast<uint64_t>(p.tbw) << 8) | p.texPsm,
                                    (static_cast<uint64_t>(x0) << 48) | (static_cast<uint64_t>(y0) << 32) |
                                        (static_cast<uint64_t>(x1) << 16) | static_cast<uint64_t>(y1));
    if (m_blocksViews.size() > 16384u)
        m_blocksViews.clear();
    BlocksView &view = m_blocksViews[viewKey];
    // Written since: by a transfer or a primitive, or by the graphics card
    // handing back what it alone had drawn there (which marks the pages as
    // drawn into in VRAM and nothing else).
    if (view.epoch != m_watchEpoch)
    {
        if (view.serial == 0u || PagesWrittenSince(p.texture, x0, y0, x1, y1, view.serial) ||
            DrawnSince(p.texture, x0, y0, x1, y1, view.serial))
        {
            view.serial = m_writeSerial;
            view.key = BlocksKey(p.texture, x0, y0, x1, y1);
        }
        // Known or not, that stands until one of its pages is written.
        WatchPages(p.texture, x0, y0, x1, y1);
        view.epoch = m_watchEpoch;
    }
    if (view.key == 0u)
    {
        // PS2X_GS_BLOCKS_WHY=1: the textures most often turned away here,
        // and what their blocks are, every two million times; a larger
        // number is how many times instead.
        static const uint64_t whyEvery = []() -> uint64_t
        {
            const char *value = std::getenv("PS2X_GS_BLOCKS_WHY");
            const uint64_t given = value != nullptr ? std::strtoull(value, nullptr, 10) : 0u;
            return given > 1u ? given : (given == 1u ? 2000000u : 0u);
        }();
        if (whyEvery != 0u)
        {
            struct Why
            {
                uint64_t count = 0;
                uint32_t tbp0 = 0, tbw = 0, psm = 0;
                int x0 = 0, y0 = 0, x1 = 0, y1 = 0, blocks = 0, never = 0, drawn = 0, pieces = 0;
            };
            static std::unordered_map<uint64_t, Why> whys;
            static uint64_t turnedAway = 0;
            Why &why = whys[viewKey];
            if (why.count++ % 65536u == 0u)
            {
                why.tbp0 = p.tbp0;
                why.tbw = p.tbw;
                why.psm = p.texPsm;
                why.x0 = x0;
                why.y0 = y0;
                why.x1 = x1;
                why.y1 = y1;
                why.blocks = why.never = why.drawn = why.pieces = 0;
                const int tileW = p.texture.unitBits == 32u ? 8 : (p.texture.unitBits == 4u ? 32 : 16);
                const int tileH = p.texture.unitBits >= 16u ? 8 : 16;
                for (int y = y0 & ~(tileH - 1); y <= y1; y += tileH)
                {
                    for (int x = x0 & ~(tileW - 1); x <= x1; x += tileW)
                    {
                        const uint32_t block = ((p.texture.unit(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) * p.texture.unitBits) >> 11) & 0x3FFFu;
                        ++why.blocks;
                        if (m_blockUploadSerial[block] == 0u)
                            ++why.never;
                        else if (m_blockUploadSerial[block] <= m_pageVramDrawSerial[block >> 5])
                            ++why.drawn;
                        else if (m_blockContent[block] == 0u)
                            ++why.pieces;
                    }
                }
            }
            if (++turnedAway % whyEvery == 0u)
            {
                std::vector<const Why *> most;
                for (const auto &entry : whys)
                    most.push_back(&entry.second);
                std::sort(most.begin(), most.end(), [](const Why *left, const Why *right)
                          { return left->count > right->count; });
                std::fprintf(stderr, "[gs-blocks] %llu times %zu textures or parts of one were not all uploaded images:\n",
                             static_cast<unsigned long long>(turnedAway), most.size());
                for (size_t i = 0; i < most.size() && i < 12u; ++i)
                    std::fprintf(stderr, "[gs-blocks]   %9llu  tbp0=%04x tbw=%u psm=%02x (%d,%d)-(%d,%d): of %d blocks %d never uploaded, %d drawn over, %d not known (cut short, or part of a block)\n",
                                 static_cast<unsigned long long>(most[i]->count), most[i]->tbp0, most[i]->tbw, most[i]->psm,
                                 most[i]->x0, most[i]->y0, most[i]->x1, most[i]->y1, most[i]->blocks, most[i]->never, most[i]->drawn,
                                 most[i]->pieces);
            }
        }
        return nullptr;
    }

    uint64_t key = mixKey(ConversionKey(p), view.key);
    key = mixKey(key, (1ull << 63) | (static_cast<uint64_t>(p.texPsm) << 48) | (static_cast<uint64_t>(p.tbw) << 32) |
                          (static_cast<uint64_t>(width) << 16) | static_cast<uint64_t>(height));
    if (mostDecodes != 0u && view.decodes >= mostDecodes && m_decodedTextures.find(key) == m_decodedTextures.end())
        return nullptr;
    const auto [it, inserted] = m_decodedTextures.try_emplace(key);
    DecodedTexture &copy = it->second;
    copy.lastUsed = ++m_decodedUseClock;
    if (inserted)
    {
        decodedNow = true;
        ++view.decodes;
        // The images are on their way into VRAM, if they are not there yet.
        FlushPrimitivesTouching(p.texture, x0, y0, x1, y1, false, "texture");
        copy.width = width;
        copy.height = height;
        copy.pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0u);
        for (int v = y0; v <= y1; ++v)
        {
            uint32_t *out = copy.pixels.data() + static_cast<size_t>(v - y0) * static_cast<size_t>(width);
            for (int u = x0; u <= x1; ++u)
                out[u - x0] = p.fetch(u, v);
        }
        m_decodedBytes += copy.pixels.size() * sizeof(uint32_t);
        ForgetOldDecodedTextures();
    }
    return &copy;
}

// Drops copies that have not been used for a while once they add up to a lot
// of memory. Queued primitives hold pointers into them, so those are drawn
// first.
void GSCpuBackend::ForgetOldDecodedTextures()
{
    constexpr uint64_t kBudgetBytes = 256ull << 20;
    if (m_decodedBytes <= kBudgetBytes)
        return;
    FlushPrimitives();
    ++m_copiesForgotten;
    // In texture lookups, one per primitive: a few seconds of drawing.
    for (uint64_t unusedFor = 2000000u; m_decodedBytes > kBudgetBytes / 2u && unusedFor >= 2000u; unusedFor /= 10u)
    {
        for (auto entry = m_decodedTextures.begin(); entry != m_decodedTextures.end();)
        {
            if (entry->second.lastUsed + unusedFor < m_decodedUseClock)
            {
                GpuForgetTexture(entry->second.gpuTexture);
                m_decodedBytes -= entry->second.pixels.size() * sizeof(uint32_t);
                entry = m_decodedTextures.erase(entry);
            }
            else
                ++entry;
        }
    }
}

bool GSCpuBackend::UseReferenceRasteriser()
{
    static const bool reference = []
    {
        const char *value = std::getenv("PS2X_GS_REFERENCE");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }();
    return reference;
}

// PS2X_GS_STATS=2: thread time and pixels per kind of primitive (which
// combination of pipeline features), to see which loops are worth specialising.
namespace
{
    struct RasterClass
    {
        std::atomic<uint32_t> key{0};
        std::atomic<uint64_t> nanoseconds{0}, pixels{0}, calls{0}, rows{0}, blocks{0};
    };
    constexpr size_t kRasterClassSlots = 1024u;
    RasterClass g_rasterClasses[kRasterClassSlots];

    bool rasterClassStatsWanted()
    {
        static const bool wanted = []
        {
            const char *value = std::getenv("PS2X_GS_STATS");
            return value != nullptr && std::atoi(value) >= 2;
        }();
        return wanted;
    }

    void addRasterClassSample(uint32_t key, uint64_t nanoseconds, uint64_t pixels, uint64_t rows, uint64_t blocks)
    {
        key |= 0x80000000u; // never zero, which marks a free slot
        for (size_t probe = 0, slot = (key * 0x9E3779B1u) >> 22; probe < kRasterClassSlots; ++probe, slot = (slot + 1u) % kRasterClassSlots)
        {
            RasterClass &entry = g_rasterClasses[slot];
            uint32_t seen = entry.key.load(std::memory_order_relaxed);
            if (seen == 0u && entry.key.compare_exchange_strong(seen, key, std::memory_order_relaxed))
                seen = key;
            if (seen != key)
                continue;
            entry.nanoseconds.fetch_add(nanoseconds, std::memory_order_relaxed);
            entry.pixels.fetch_add(pixels, std::memory_order_relaxed);
            entry.calls.fetch_add(1u, std::memory_order_relaxed);
            entry.rows.fetch_add(rows, std::memory_order_relaxed);
            entry.blocks.fetch_add(blocks, std::memory_order_relaxed);
            return;
        }
    }

    void printRasterClasses()
    {
        struct Line
        {
            uint32_t key;
            uint64_t nanoseconds, pixels, calls, rows, blocks;
        };
        std::vector<Line> lines;
        uint64_t total = 0;
        for (const RasterClass &entry : g_rasterClasses)
        {
            const uint32_t key = entry.key.load(std::memory_order_relaxed);
            if (key == 0u)
                continue;
            lines.push_back({key, entry.nanoseconds.load(), entry.pixels.load(), entry.calls.load(), entry.rows.load(), entry.blocks.load()});
            total += lines.back().nanoseconds;
        }
        std::sort(lines.begin(), lines.end(), [](const Line &a, const Line &b)
                  { return a.nanoseconds > b.nanoseconds; });
        std::fprintf(stderr, "[gs-classes] %.2fs of thread time in %zu classes\n", static_cast<double>(total) * 1e-9, lines.size());
        static const char *const kTexKinds[8] = {"32", "24", "16", "8", "8H", "4", "4HL", "4HH"};
        for (size_t i = 0; i < lines.size() && i < 24u; ++i)
        {
            const Line &line = lines[i];
            const uint32_t k = line.key;
            char text[160];
            std::snprintf(text, sizeof(text), "%s%s%s%s%s%s%s ztst=%u%s%s%s tfx=%u%s tex=%s frame=%u depth=%u%s%s%s",
                          (k & 1u) ? "sprite" : "tri", (k & 2u) ? " tme" : "", (k & 4u) ? " linear" : "", (k & 8u) ? " decoded" : "",
                          (k & 16u) ? " fge" : "", (k & 32u) ? " abe" : "", (k & 64u) ? " atest" : "", (k >> 7) & 3u,
                          (k & 0x200u) ? " zmask" : "", (k & 0x400u) ? " fst" : "", (k & 0x800u) ? " gouraud" : "", (k >> 12) & 3u,
                          (k & 0x4000u) ? " tcc" : "", kTexKinds[(k >> 15) & 7u], (k >> 18) & 3u, (k >> 20) & 3u,
                          (k & 0x400000u) ? " date" : "", (k & 0x800000u) ? " fbmsk" : "",
                          (k & 0x1000000u) ? " samples-its-target" : "");
            std::fprintf(stderr, "[gs-classes] %5.1f%% %6.1f ns/px %8.2fM px %8llu calls %5.1f rows/call %5.1f px/row %4.1f px/block  %s\n",
                         100.0 * static_cast<double>(line.nanoseconds) / static_cast<double>(std::max<uint64_t>(total, 1u)),
                         static_cast<double>(line.nanoseconds) / static_cast<double>(std::max<uint64_t>(line.pixels, 1u)),
                         static_cast<double>(line.pixels) * 1e-6, (unsigned long long)line.calls,
                         static_cast<double>(line.rows) / static_cast<double>(std::max<uint64_t>(line.calls, 1u)),
                         static_cast<double>(line.pixels) / static_cast<double>(std::max<uint64_t>(line.rows, 1u)),
                         static_cast<double>(line.pixels) / static_cast<double>(std::max<uint64_t>(line.blocks, 1u)), text);
        }
    }
}

// A primitive ready to rasterise: its pipeline, its bounds on the target and
// the per-primitive constants of the walk.
struct GSCpuBackend::PreparedPrimitive
{
    FastPipeline pipeline;
    GSVertex v[3];
    bool sprite = false;
    bool line = false;
    bool gouraud = false;
    int minX = 0, minY = 0, maxX = -1, maxY = -1;
    // Line: its end points (the bounds above are clipped to the scissor).
    int lineX0 = 0, lineY0 = 0, lineX1 = 0, lineY1 = 0;

    // Triangle: barycentric planes measured from vertex 2.
    float fx2 = 0.0f, fy2 = 0.0f;
    float wa[3]{}, wb[3]{}, wc[3]{};
    float invWa[3]{}; // 1 / wa, zero for an edge that does not cross rows
    bool ownsEdge[3]{};
    // The same three edges in integers, for deciding which pixels are inside:
    // edge i at a pixel centre (X, Y), in sixteenths of a pixel, is
    // edgeA[i] * (X - x2) + edgeB[i] * (Y - y2) + edgeC[i], positive inside.
    // Exact, so that two triangles sharing an edge agree about every pixel on
    // it: floats left pinholes along the seam.
    int64_t edgeA[3]{}, edgeB[3]{}, edgeC[3]{};
    int32_t x2Sixteenths = 0, y2Sixteenths = 0;
    // Each interpolated attribute as a plane: value at vertex 2, and its
    // change per pixel in x and in y.
    struct Plane
    {
        float base = 0.0f, dx = 0.0f, dy = 0.0f;
    };
    Plane red, green, blue, alpha, fog, texS, texT, texQ;
    double zBase = 0.0, zDx = 0.0, zDy = 0.0;

    // Sprite: its unclipped origin and size, and texel coordinates at the
    // corners.
    int originX = 0, originY = 0;
    float spanX = 1.0f, spanY = 1.0f;
    float tu0 = 0.0f, tv0 = 0.0f, tu1 = 0.0f, tv1 = 0.0f;
    // A sprite put between pixels (NarrowFlat): where its sides are and the
    // texel coordinates there, for a surface with more pixels than the
    // game's to draw it where it is.
    bool placed = false;
    float sideX0 = 0.0f, sideX1 = 0.0f, sideU0 = 0.0f, sideU1 = 0.0f;

    // A sprite drawn into the shadow that only copies a frame buffer (see
    // PrepareBlit): where the pixels come from, which may be the shadow as
    // well, and how much larger that copy of the texture is.
    bool blit = false;
    const uint8_t *blitSource = nullptr;
    uint32_t blitMask = 0;
    GSMem::SurfaceLayout blitLayout;
    int blitScaleX = 1, blitScaleY = 1;
    int blitMaxU = 0, blitMaxV = 0;

    bool empty() const { return maxX < minX || maxY < minY; }
};

// Primitives waiting to be drawn, and the pool that draws them.
//
// The GS thread collects primitives and hands them over a batch at a time; the
// pool draws the batches one after another, in the order they were handed
// over, while the GS thread carries on decoding. Within a batch rows are given
// out in bands, and within a band primitives are drawn in submission order, so
// the pixels are the ones drawing them one by one would give. A primitive
// that samples what it draws is a batch by itself and all one band: every
// pixel of it may read the ones before, so one thread draws its rows in order.
// (Unless its rows, or its columns, have nothing to do with each other: see
// sharingOf.)
//
// What keeps that safe is knowing which VRAM pages the primitives not yet
// drawn write and read: anything else that reads or writes VRAM (a transfer, a
// CLUT load, decoding a texture, the display) first waits for the pool if its
// pages are among them.
struct GSCpuBackend::RasterQueue
{
    static constexpr int kBandHeight = 16;
    // Columns to a strip (Sharing::Strips). A multiple of 8, and strips
    // start at multiples of it: a 32-bit block is 8 pixels by 8, so no two
    // strips write one block. sharingOf, which steps each column as its
    // strip will, and DrawFast, which cuts the strips, both go by it and
    // have to cut at the same columns.
    static constexpr int kStripWidth = 32;

    // How the pool draws a batch: its rows shared out in bands; all of it
    // as one band; or each of its primitives as a band, which are strips of
    // one sprite side by side, each drawn from its first row to its last.
    enum class Sharing
    {
        Bands,
        Whole,
        Strips,
    };

    // How a sprite that samples the frame it draws may be shared out.
    //
    // A pixel of one may read pixels stored before it, so as a rule its
    // pixels go in order, one thread's work (Whole). But the blur such
    // sprites are for is often two of them, each a whole pixel across or
    // down from the frame it reads (a smear to the right, then a smear
    // down, where the depth test passes): a pixel of the first takes the
    // one to its left and nothing else, a pixel of the second the one
    // above it.
    //  - Where every row reads its own row and no other, rows have nothing
    //    to do with each other: Bands.
    //  - Where every column reads its own column and no other, columns have
    //    nothing to do with each other, whichever rows they read: Strips,
    //    each drawn top to bottom by one thread.
    // That goes by the texels the loop addresses, after wrapping and
    // clamping (clamped to a last row, the rows past it read another row
    // than their own), for every row and every column drawn; and it holds
    // only for the loop that fetches no texel of no weight (sampleInRows),
    // since a fetch from another thread's rows or columns is a read racing
    // its writes, whatever is done with the value. The depth is tested at
    // the pixel's own place and not stored.
    static Sharing sharingOf(const PreparedPrimitive &primitive)
    {
        const FastPipeline &p = primitive.pipeline;
        // (With PS2X_GS_PROBE the general loop draws it, which reports, and
        // which fetches texels of no weight: one thread, then.)
        if (!primitive.sprite || primitive.blit || !p.samplesInRows() || !p.blendsTestedInto32() || pixelProbe().set)
            return Sharing::Whole;
        // Texel (x, y) has to be pixel (x, y); and the depth it is tested
        // against has to lie elsewhere: the frame's pages against the
        // depth's, over the sprite's rectangle (that the depth is not
        // stored is blendsTestedInto32's).
        const GSMem::SurfaceLayout &texture = p.texture, &frame = p.frame;
        if (texture.table != frame.table || texture.basePage != frame.basePage || texture.pagesPerRow != frame.pagesPerRow ||
            texture.pageWidthShift != frame.pageWidthShift || texture.pageHeightShift != frame.pageHeightShift ||
            texture.unitsPerPageShift != frame.unitsPerPageShift || texture.spillsIntoNextPage != frame.spillsIntoNextPage)
            return Sharing::Whole;
        PageSet drawn{}, tested{};
        addPages(drawn, frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        addPages(tested, p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        if (intersects(drawn, tested))
            return Sharing::Whole;

        // The coordinates as RasteriseRowsScalar steps them.
        const float stepU = (primitive.tu1 - primitive.tu0) / primitive.spanX;
        const float stepV = (primitive.tv1 - primitive.tv0) / primitive.spanY;
        const bool fst = p.fst;
        auto quantise = [fst](float coordinate)
        {
            return fst ? static_cast<float>(clampInt(static_cast<int>((coordinate * 16.0f) + 0.5f), 0, 0xFFFF)) * 0.0625f
                       : coordinate;
        };
        bool ownRows = true;
        for (int y = primitive.minY; y <= primitive.maxY && ownRows; ++y)
        {
            const FastPipeline::TexelPair at =
                p.texelRowsAt(quantise(primitive.tv0 + (static_cast<float>(y - primitive.originY) + 0.5f) * stepV));
            ownRows = at.weight == 0u && at.first == y;
        }
        if (ownRows)
            return Sharing::Bands;
        // A strip steps its columns from its own first one.
        for (int x = primitive.minX; x <= primitive.maxX; ++x)
        {
            const int first = std::max(primitive.minX, x - x % kStripWidth);
            const float rowU = primitive.tu0 + (static_cast<float>(first - primitive.originX) + 0.5f) * stepU;
            const FastPipeline::TexelPair at = p.texelColumnsAt(quantise(rowU + static_cast<float>(x - first) * stepU));
            if (at.weight != 0u || at.first != x)
                return Sharing::Whole;
        }
        return Sharing::Strips;
    }
    // Bounding-box pixels worth waking an idle pool for.
    static constexpr uint64_t kEagerPixels = 24000u;
    static constexpr size_t kMaxPending = 4096u;
    // Primitives the pool may have outstanding before the GS thread stops to
    // help, so a slow pool cannot fall behind without limit.
    static constexpr size_t kMaxInFlight = 24000u;

    // --- GS thread only -----------------------------------------------------
    std::vector<PreparedPrimitive> pending;
    uint64_t pendingPixels = 0;
    PageSet written{}; // pages pending primitives write
    PageSet read{};    // pages of textures they sample from VRAM as they are drawn
    // Batches are numbered as they are handed over. For every page, the last
    // batch that writes it and the last that reads it: once that one has been
    // retired, nothing outstanding touches the page.
    uint64_t submitted = 0;
    std::array<uint64_t, kPageCount> pageWriter{};
    std::array<uint64_t, kPageCount> pageReader{};
    // Target of the pending primitives.
    uint32_t fbp = 0, fbw = 0, zbp = 0;
    uint8_t fpsm = 0, zpsm = 0;

    // --- shared with the pool -----------------------------------------------
    // A batch is primitives to draw or, in their place, an image to store
    // (a host-to-local transfer): both write VRAM and keep their order.
    struct Batch
    {
        std::vector<PreparedPrimitive> primitives;
        bool image = false;
        uint8_t *vram = nullptr;
        GSMem::SurfaceLayout layout;
        uint8_t dpsm = 0;
        uint32_t streamBits = 0, dsax = 0, dsay = 0, rrw = 0, rrh = 0;
        std::vector<uint8_t> data;
        size_t weight = 0; // what it counts for against kMaxInFlight
        uint64_t number = 0;
        int firstRow = 0;
        int bandHeight = kBandHeight;
        int bandCount = 0;
        std::atomic<int> nextBand{0};
        int drawing = 0; // threads inside drawBands (under the mutex)
        // Each primitive is a band: Sharing::Strips.
        bool strips = false;
        // PS2X_GS_STATS: when its first band was taken and its last, and the
        // time threads have spent in it.
        bool whole = false;
        int64_t firstTakenNs = 0, threadNs = 0;
        std::atomic<int64_t> lastTakenNs{0};
    };
    std::vector<std::thread> workers;
    std::mutex mutex;
    std::condition_variable wake; // the front batch has bands to take
    std::condition_variable done; // a batch was finished
    std::deque<Batch *> flight;   // handed over, in order; only the front one is drawn
    std::vector<Batch *> spare;
    size_t flightPrimitives = 0;
    std::atomic<uint64_t> retired{0}; // number of the last batch drawn completely
    bool quit = false;

    static void drawBands(Batch &batch)
    {
        for (;;)
        {
            const int band = batch.nextBand.fetch_add(1, std::memory_order_relaxed);
            if (band >= batch.bandCount)
                return;
            if (band == batch.bandCount - 1 && wantStats())
                batch.lastTakenNs.store(nowNs(), std::memory_order_relaxed);
            const int bandFirst = batch.firstRow + band * batch.bandHeight;
            const int bandLast = bandFirst + batch.bandHeight - 1;
            if (batch.image)
            {
                // firstRow is a multiple of the band height: see StoreImagePixels.
                const int y0 = std::max(bandFirst, static_cast<int>(batch.dsay));
                const int y1 = std::min(bandLast, static_cast<int>(batch.dsay + batch.rrh) - 1);
                if (y0 <= y1)
                {
                    StoreImagePixels(batch.vram, batch.layout, batch.dpsm, batch.streamBits, batch.dsax, batch.dsay, batch.rrw,
                                     (static_cast<uint32_t>(y0) - batch.dsay) * batch.rrw,
                                     (static_cast<uint32_t>(y1) - batch.dsay + 1u) * batch.rrw, batch.data.data(), batch.data.size(), 0u);
                }
                continue;
            }
            if (batch.strips)
            {
                const PreparedPrimitive &strip = batch.primitives[static_cast<size_t>(band)];
                Rasterise(strip, strip.minY, strip.maxY);
                continue;
            }
            for (const PreparedPrimitive &primitive : batch.primitives)
            {
                const int y0 = std::max(primitive.minY, bandFirst);
                const int y1 = std::min(primitive.maxY, bandLast);
                if (y0 <= y1)
                    Rasterise(primitive, y0, y1);
            }
        }
    }

    // Draws bands of the front batch until none are left to take, and retires
    // the batch if this was the last thread in it. Takes and returns the lock
    // held. False when there was no band to take.
    bool drawFront(std::unique_lock<std::mutex> &lock)
    {
        if (flight.empty())
            return false;
        Batch *batch = flight.front();
        if (batch->nextBand.load(std::memory_order_relaxed) >= batch->bandCount)
            return false;
        ++batch->drawing;
        const bool timed = wantStats();
        int64_t entered = 0;
        if (timed)
        {
            entered = nowNs();
            if (batch->firstTakenNs == 0)
            {
                batch->firstTakenNs = entered;
                if (pool.waitingAtDone)
                {
                    ++pool.gaps;
                    pool.gapNs += entered - pool.lastDoneNs;
                }
            }
        }
        lock.unlock();
        drawBands(*batch);
        const int64_t left = timed ? nowNs() : 0;
        lock.lock();
        if (timed)
            batch->threadNs += left - entered;
        if (--batch->drawing == 0)
        {
            if (timed)
            {
                const int64_t doneNs = nowNs();
                PoolStats::Kind &kind = pool.kind[batch->image ? 0 : (batch->whole ? 1 : 2)];
                ++kind.batches;
                kind.bands += static_cast<uint64_t>(batch->bandCount);
                kind.wallNs += doneNs - batch->firstTakenNs;
                kind.threadNs += batch->threadNs;
                kind.tailNs += doneNs - batch->lastTakenNs.load(std::memory_order_relaxed);
                pool.lastDoneNs = doneNs;
                pool.waitingAtDone = flight.size() > 1u;
                batch->firstTakenNs = 0;
                batch->threadNs = 0;
            }
            flight.pop_front();
            flightPrimitives -= batch->weight;
            batch->primitives.clear();
            batch->data.clear();
            spare.push_back(batch);
            retired.store(batch->number, std::memory_order_release);
            done.notify_all();
            if (!flight.empty())
                wake.notify_all();
        }
        return true;
    }

    void workerLoop()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (!quit)
        {
            if (!drawFront(lock))
                wake.wait(lock);
        }
    }

    void startWorkers()
    {
        if (!workers.empty())
            return;
        // Leave cores for the EE, VU1, the GS thread and the window. On
        // Apple's processors the cores past the first six or so are
        // efficiency cores, which would only hold a band up; elsewhere a
        // few more help, until the EE is what everything waits for.
        // performance.raster_threads in the settings file (PS2X_GS_THREADS)
        // says how many threads draw, this one included.
        unsigned count = std::thread::hardware_concurrency();
#if defined(__APPLE__)
        constexpr unsigned kMost = 6u;
#else
        constexpr unsigned kMost = 8u;
#endif
        count = count > 3u ? std::min(count - 3u, kMost) : 0u;
        if (const char *value = ps2x::setting("PS2X_GS_THREADS", "performance.raster_threads"))
            count = static_cast<unsigned>(std::max(0, std::atoi(value) - 1));
        for (unsigned i = 0; i < count; ++i)
            workers.emplace_back([this]
                                 { workerLoop(); });
    }

    bool busy() const
    {
        return retired.load(std::memory_order_acquire) != submitted;
    }

    // The last batch handed over that touches any of `pages`.
    static uint64_t lastBatch(const PageSet &pages, const std::array<uint64_t, kPageCount> &lastUse)
    {
        uint64_t last = 0;
        for (size_t word = 0; word < pages.size(); ++word)
        {
            for (uint64_t bits = pages[word]; bits != 0u; bits &= bits - 1u)
                last = std::max(last, lastUse[word * 64u + static_cast<size_t>(std::countr_zero(bits))]);
        }
        return last;
    }

    // PS2X_GS_STATS=1: how the queue is being used, every few thousand batches.
    static constexpr int kReasonCount = 17;
    struct Stats
    {
        uint64_t batches = 0, primitives = 0, waits = 0, images = 0, imageBytes = 0;
        double waitSeconds = 0.0;
        uint64_t reason[kReasonCount]{};
        uint64_t waitsFor[kReasonCount]{};
        double waitSecondsFor[kReasonCount]{};
        // The buffers of the last primitive handed over as one band.
        uint32_t wholeFbp = 0, wholeZbp = 0;
        uint8_t wholeZpsm = 0, wholeZtst = 0;
    } stats;

    // PS2X_GS_STATS=1, [gs-pool]: where the pool's time goes, by kind of
    // batch. A frame's batches are drawn one after another, so the pool is
    // as full as each batch can keep its threads: an image or a batch of one
    // band has work for one; a batch in bands has work for as many threads
    // as it has bands, until the last band is taken, and from then to its
    // end for fewer and fewer; and between two batches the threads have to
    // be woken. Under the mutex.
    struct PoolStats
    {
        struct Kind
        {
            uint64_t batches = 0, bands = 0;
            int64_t wallNs = 0;   // first band taken to the batch done
            int64_t threadNs = 0; // spent in it, all threads together
            int64_t tailNs = 0;   // last band taken to the batch done
        };
        Kind kind[3]; // an image, one band, in bands
        uint64_t gaps = 0;
        int64_t gapNs = 0; // a batch done to the first band of the next taken, when the next was waiting
        int64_t lastDoneNs = 0;
        bool waitingAtDone = false;
    } pool;

    static int64_t nowNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    static int reasonSlot(const char *why)
    {
        static const char *const kReasons[kReasonCount] = {"target", "texture", "direct", "full", "upload", "idle", "present", "clut", "sync", "move", "reference", "vram", "snapshot", "clear", "reset", "ahead", "other"};
        if (why)
            for (int i = 0; i < kReasonCount - 1; ++i)
                if (std::strcmp(why, kReasons[i]) == 0)
                    return i;
        return kReasonCount - 1;
    }

    static bool wantStats()
    {
        static const bool wanted = []
        {
            const char *value = std::getenv("PS2X_GS_STATS");
            return value != nullptr && value[0] != '\0' && value[0] != '0';
        }();
        return wanted;
    }

    // Hands the pending primitives to the pool. Does not wait for them.
    // Whole: as one band, for one thread to draw from the first row to the
    // last. Strips: each of them a band, drawn so.
    void submit(const char *why = nullptr, Sharing sharing = Sharing::Bands)
    {
        if (pending.empty())
            return;

        if (wantStats())
        {
            static const char *const kReasons[kReasonCount] = {"target", "texture", "direct", "full", "upload", "idle", "present", "clut", "sync", "move", "reference", "vram", "snapshot", "clear", "reset", "ahead", "other"};
            ++stats.reason[reasonSlot(why)];
            ++stats.batches;
            stats.primitives += pending.size();
            if (stats.batches % 4000u == 0u)
            {
                std::fprintf(stderr, "[gs-queue] batches=%llu prims/batch=%.1f; handed over for",
                             (unsigned long long)stats.batches,
                             static_cast<double>(stats.primitives) / static_cast<double>(stats.batches));
                for (int i = 0; i < kReasonCount; ++i)
                    std::fprintf(stderr, " %s=%llu", kReasons[i], (unsigned long long)stats.reason[i]);
                std::fprintf(stderr, "; %llu images (%llu MB) stored by the pool; the GS thread waited for the pool %llu times, %.2fs:",
                             (unsigned long long)stats.images, (unsigned long long)(stats.imageBytes >> 20),
                             (unsigned long long)stats.waits, stats.waitSeconds);
                for (int i = 0; i < kReasonCount; ++i)
                    if (stats.waitsFor[i] != 0u)
                        std::fprintf(stderr, " %s %llu/%.2fs", kReasons[i], (unsigned long long)stats.waitsFor[i], stats.waitSecondsFor[i]);
                std::fprintf(stderr, "\n");
                PoolStats now;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    now = pool;
                }
                const auto seconds = [](int64_t ns) { return static_cast<double>(ns) * 1.0e-9; };
                const PoolStats::Kind &images = now.kind[0], &one = now.kind[1], &bands = now.kind[2];
                std::fprintf(stderr,
                             "[gs-pool] %zu threads, and the GS thread when it waits; images: %llu batches, %.2fs from the first band taken to done, %.2fs of thread time; "
                             "one band: %llu, %.2fs, %.2fs (the last: FRAME fbp=0x%x, ZBUF zbp=0x%x psm=0x%x, ztst %u); "
                             "in bands: %llu batches of %.1f bands, %.2fs, %.2fs of thread time, %.2fs of it after the last band was taken; "
                             "between a batch done and the first band of one that was waiting: %llu times, %.2fs\n",
                             workers.size(), (unsigned long long)images.batches, seconds(images.wallNs), seconds(images.threadNs),
                             (unsigned long long)one.batches, seconds(one.wallNs), seconds(one.threadNs), stats.wholeFbp, stats.wholeZbp,
                             static_cast<unsigned>(stats.wholeZpsm), static_cast<unsigned>(stats.wholeZtst),
                             (unsigned long long)bands.batches,
                             bands.batches ? static_cast<double>(bands.bands) / static_cast<double>(bands.batches) : 0.0, seconds(bands.wallNs),
                             seconds(bands.threadNs), seconds(bands.tailNs), (unsigned long long)now.gaps, seconds(now.gapNs));
                if (rasterClassStatsWanted() && stats.batches % 16000u == 0u)
                    printRasterClasses();
            }
        }

        int top = pending.front().minY;
        int bottom = pending.front().maxY;
        for (const PreparedPrimitive &primitive : pending)
        {
            top = std::min(top, primitive.minY);
            bottom = std::max(bottom, primitive.maxY);
        }

        startWorkers();
        Batch *batch = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!spare.empty())
            {
                batch = spare.back();
                spare.pop_back();
            }
        }
        if (!batch)
            batch = new Batch();
        batch->primitives.swap(pending);
        batch->image = false;
        batch->weight = batch->primitives.size();
        batch->number = ++submitted;
        batch->firstRow = top;
        batch->whole = sharing == Sharing::Whole;
        batch->strips = sharing == Sharing::Strips;
        batch->bandHeight = sharing == Sharing::Bands ? kBandHeight : bottom - top + 1;
        batch->bandCount = batch->strips ? static_cast<int>(batch->primitives.size()) : (bottom - top) / batch->bandHeight + 1;
        batch->nextBand.store(0, std::memory_order_relaxed);
        batch->drawing = 0;

        for (size_t word = 0; word < written.size(); ++word)
        {
            for (uint64_t bits = written[word]; bits != 0u; bits &= bits - 1u)
                pageWriter[word * 64u + static_cast<size_t>(std::countr_zero(bits))] = submitted;
            for (uint64_t bits = read[word]; bits != 0u; bits &= bits - 1u)
                pageReader[word * 64u + static_cast<size_t>(std::countr_zero(bits))] = submitted;
        }
        pendingPixels = 0;
        written.fill(0u);
        read.fill(0u);

        size_t outstanding = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            flight.push_back(batch);
            flightPrimitives += batch->weight;
            outstanding = flightPrimitives;
        }
        wake.notify_all();

        if (workers.empty())
            waitIdle();
        else if (outstanding > kMaxInFlight)
            waitUntil(kMaxInFlight / 2u);
    }

    // Hands the pool an image to store in the pages `pages`, after everything
    // handed over so far. Does not wait for it.
    void submitImage(uint8_t *vram, const GSMem::SurfaceLayout &layout, uint8_t dpsm, uint32_t streamBits, uint32_t dsax,
                     uint32_t dsay, uint32_t rrw, uint32_t rrh, const uint8_t *data, size_t bytes, const PageSet &pages)
    {
        startWorkers();
        Batch *batch = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!spare.empty())
            {
                batch = spare.back();
                spare.pop_back();
            }
        }
        if (!batch)
            batch = new Batch();
        batch->image = true;
        batch->vram = vram;
        batch->layout = layout;
        batch->dpsm = dpsm;
        batch->streamBits = streamBits;
        batch->dsax = dsax;
        batch->dsay = dsay;
        batch->rrw = rrw;
        batch->rrh = rrh;
        batch->data.assign(data, data + bytes);
        batch->weight = bytes / 256u + 1u;
        batch->number = ++submitted;
        batch->firstRow = static_cast<int>(dsay - dsay % static_cast<uint32_t>(kBandHeight));
        batch->whole = false;
        batch->strips = false;
        batch->bandHeight = kBandHeight;
        batch->bandCount = (static_cast<int>(dsay + rrh) - 1 - batch->firstRow) / kBandHeight + 1;
        batch->nextBand.store(0, std::memory_order_relaxed);
        batch->drawing = 0;
        for (size_t word = 0; word < pages.size(); ++word)
        {
            for (uint64_t bits = pages[word]; bits != 0u; bits &= bits - 1u)
                pageWriter[word * 64u + static_cast<size_t>(std::countr_zero(bits))] = submitted;
        }
        if (wantStats())
        {
            ++stats.images;
            stats.imageBytes += bytes;
        }

        size_t outstanding = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            flight.push_back(batch);
            flightPrimitives += batch->weight;
            outstanding = flightPrimitives;
        }
        // One thread is enough for a few bands.
        if (batch->bandCount <= 8)
            wake.notify_one();
        else
            wake.notify_all();

        if (workers.empty())
            waitIdle();
        else if (outstanding > kMaxInFlight)
            waitUntil(kMaxInFlight / 2u);
    }

    // Helps the pool until it has at most `limit` primitives left.
    void waitUntil(size_t limit)
    {
        const bool timed = wantStats();
        const auto start = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        {
            std::unique_lock<std::mutex> lock(mutex);
            while (flightPrimitives > limit)
            {
                if (!drawFront(lock))
                    done.wait(lock);
            }
        }
        if (timed)
        {
            // Too far ahead of the pool: it has more outstanding than it may.
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            ++stats.waits;
            stats.waitSeconds += seconds;
            const int slot = reasonSlot("ahead");
            ++stats.waitsFor[slot];
            stats.waitSecondsFor[slot] += seconds;
        }
    }

    // Helps the pool until batch `number` has been drawn. Uses nothing that
    // belongs to the GS thread, so another thread may call it (with the number
    // it was given under the backend lock).
    void waitFor(uint64_t number)
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (retired.load(std::memory_order_acquire) < number)
        {
            if (!drawFront(lock))
                done.wait(lock);
        }
    }

    // As waitFor, on the GS thread, counted in the statistics.
    void waitForCounted(uint64_t number, const char *why = nullptr)
    {
        if (retired.load(std::memory_order_acquire) >= number)
            return;
        const bool timed = wantStats();
        const auto start = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        waitFor(number);
        if (timed)
        {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            ++stats.waits;
            stats.waitSeconds += seconds;
            const int slot = reasonSlot(why);
            ++stats.waitsFor[slot];
            stats.waitSecondsFor[slot] += seconds;
        }
    }

    // Returns once everything handed over has been drawn.
    void waitIdle(const char *why = nullptr)
    {
        waitForCounted(submitted, why);
    }

    // Hands over and waits: everything queued is in VRAM on return.
    void run(const char *why = nullptr)
    {
        submit(why);
        waitIdle(why);
    }

    ~RasterQueue()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            quit = true;
        }
        wake.notify_all();
        for (std::thread &worker : workers)
            worker.join();
        for (Batch *batch : flight)
            delete batch;
        for (Batch *batch : spare)
            delete batch;
    }
};

void GSCpuBackend::RasterQueueDeleter::operator()(RasterQueue *queue) const
{
    delete queue;
}

bool GSCpuBackend::HasQueuedPrimitives() const
{
    return m_rasterQueue && (!m_rasterQueue->pending.empty() || m_rasterQueue->busy());
}

void GSCpuBackend::FlushPrimitives(const char *why)
{
    if (m_rasterQueue)
        m_rasterQueue->run(why);
}

// Hands the pending primitives to the pool without waiting for them.
void GSCpuBackend::SubmitPrimitives()
{
    if (m_rasterQueue)
        m_rasterQueue->submit();
    GpuFlush();
}

// Before reading (or, with `writes`, writing) those pixels of a surface in
// VRAM: waits for queued primitives that write them and, for a writer, for
// those that still have to read them.
void GSCpuBackend::FlushPrimitivesTouching(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, bool writes,
                                           const char *why)
{
    if (const uint64_t batch = LastBatchTouching(layout, x0, y0, x1, y1, writes, why))
        m_rasterQueue->waitForCounted(batch, why);
}

// Hands over what is pending if it touches those pixels, and returns the
// number of the last outstanding batch that does (0 if none): once that batch
// has been drawn the pixels are final.
uint64_t GSCpuBackend::LastBatchTouching(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, bool writes,
                                         const char *why)
{
    if (!m_rasterQueue || !layout.table)
        return 0u;
    RasterQueue &queue = *m_rasterQueue;
    if (queue.pending.empty() && !queue.busy())
        return 0u;
    PageSet pages{};
    addPages(pages, layout, x0, y0, x1, y1);
    if (!queue.pending.empty() && (intersects(pages, queue.written) || (writes && intersects(pages, queue.read))))
        queue.submit(why);
    uint64_t last = RasterQueue::lastBatch(pages, queue.pageWriter);
    if (writes)
        last = std::max(last, RasterQueue::lastBatch(pages, queue.pageReader));
    return last > queue.retired.load(std::memory_order_acquire) ? last : 0u;
}

void GSCpuBackend::WaitForBatch(uint64_t batch)
{
    if (m_rasterQueue && batch != 0u)
        m_rasterQueue->waitFor(batch);
}

// Hands a whole host-to-local transfer to the pool, to be stored after what
// has been handed over so far.
void GSCpuBackend::QueueImage(const GSMem::SurfaceLayout &layout, uint8_t dpsm, uint32_t streamBits, uint32_t dsax, uint32_t dsay,
                              uint32_t rrw, uint32_t rrh, const uint8_t *data, size_t bytes)
{
    if (!m_rasterQueue)
        m_rasterQueue.reset(new RasterQueue());
    RasterQueue &queue = *m_rasterQueue;
    PageSet pages{};
    addPages(pages, layout, static_cast<int>(dsax), static_cast<int>(dsay), static_cast<int>(dsax + rrw) - 1,
             static_cast<int>(dsay + rrh) - 1);
    // Pending primitives that write or sample these pages come first.
    if (!queue.pending.empty() && (intersects(pages, queue.written) || intersects(pages, queue.read)))
        queue.submit("upload");
    // A small image is stored here and now when nothing the pool still has
    // touches its pages: handing it over costs more than storing it, and
    // what is drawn from it next only waits for it. (A page of text is
    // thousands of glyphs a frame, each sent and then drawn from at once:
    // this thread and the pool woke each other for every one of them, and
    // that was most of what this thread did.)
    constexpr size_t kStoredHereBytes = 4096u;
    if (bytes <= kStoredHereBytes &&
        std::max(RasterQueue::lastBatch(pages, queue.pageWriter), RasterQueue::lastBatch(pages, queue.pageReader)) <=
            queue.retired.load(std::memory_order_acquire))
    {
        StoreImagePixels(m_vram, layout, dpsm, streamBits, dsax, dsay, rrw, 0u, rrw * rrh, data, bytes, 0u);
        return;
    }
    queue.submitImage(m_vram, layout, dpsm, streamBits, dsax, dsay, rrw, rrh, data, bytes, pages);
}

// Before queueing a primitive that samples those texels while it is drawn:
// what still has to write them goes to the pool first, so it is drawn first.
void GSCpuBackend::SubmitPrimitivesWriting(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, const char *why)
{
    if (!m_rasterQueue || m_rasterQueue->pending.empty() || !layout.table)
        return;
    PageSet pages{};
    addPages(pages, layout, x0, y0, x1, y1);
    if (intersects(pages, m_rasterQueue->written))
        m_rasterQueue->submit(why);
}

// Sets `primitive` up for the triangle in `batch`. Returns false when the fast
// path cannot draw it; a primitive that covers nothing comes back empty.
[[gnu::noinline]] bool GSCpuBackend::PrepareTriangle(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive)
{
    const GSDrawState &state = batch.state;
    FastPipeline &p = primitive.pipeline;
    if (!p.setup(*this, state))
        return false;

    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const GSVertex &v2 = batch.vertices[2];
    const GSContext &ctx = state.context;

    const float ofx = static_cast<float>(ctx.xyoffset.ofx >> 4);
    const float ofy = static_cast<float>(ctx.xyoffset.ofy >> 4);
    const float fx0 = v0.x - ofx, fy0 = v0.y - ofy;
    const float fx1 = v1.x - ofx, fy1 = v1.y - ofy;
    const float fx2 = v2.x - ofx, fy2 = v2.y - ofy;

    const float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
    if (std::fabs(denom) < 0.001f)
        return true;
    const float invDenom = 1.0f / denom;

    int minX = static_cast<int>(std::floor(std::min({fx0, fx1, fx2})));
    int maxX = static_cast<int>(std::ceil(std::max({fx0, fx1, fx2})));
    int minY = static_cast<int>(std::floor(std::min({fy0, fy1, fy2})));
    int maxY = static_cast<int>(std::ceil(std::max({fy0, fy1, fy2})));
    primitive.minX = clampInt(minX, p.scissorX0, p.scissorX1);
    primitive.maxX = clampInt(maxX, p.scissorX0, p.scissorX1);
    primitive.minY = clampInt(minY, p.scissorY0, p.scissorY1);
    primitive.maxY = clampInt(maxY, p.scissorY0, p.scissorY1);

    primitive.sprite = false;
    primitive.gouraud = state.prim.iip;
    primitive.v[0] = v0;
    primitive.v[1] = v1;
    primitive.v[2] = v2;
    primitive.fx2 = fx2;
    primitive.fy2 = fy2;

    // Barycentric weights as planes over the screen, measured from vertex 2
    // (differences first, as the reference does, to keep float precision):
    // w_i = wa[i] * (px - fx2) + wb[i] * (py - fy2) + wc[i].
    float *wa = primitive.wa, *wb = primitive.wb, *wc = primitive.wc;
    wa[0] = (fy1 - fy2) * invDenom;
    wb[0] = (fx2 - fx1) * invDenom;
    wc[0] = 0.0f;
    wa[1] = (fy2 - fy0) * invDenom;
    wb[1] = (fx0 - fx2) * invDenom;
    wc[1] = 0.0f;
    wa[2] = -wa[0] - wa[1];
    wb[2] = -wb[0] - wb[1];
    wc[2] = 1.0f;

    // The edges again in integers (vertex coordinates are whole sixteenths).
    {
        const int64_t x0 = std::lround(fx0 * 16.0f), y0 = std::lround(fy0 * 16.0f);
        const int64_t x1 = std::lround(fx1 * 16.0f), y1 = std::lround(fy1 * 16.0f);
        const int64_t x2 = std::lround(fx2 * 16.0f), y2 = std::lround(fy2 * 16.0f);
        const int64_t area = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
        if (area == 0)
            return true;
        const int64_t sign = area > 0 ? 1 : -1;
        primitive.x2Sixteenths = static_cast<int32_t>(x2);
        primitive.y2Sixteenths = static_cast<int32_t>(y2);
        primitive.edgeA[0] = sign * (y1 - y2);
        primitive.edgeB[0] = sign * (x2 - x1);
        primitive.edgeC[0] = 0;
        primitive.edgeA[1] = sign * (y2 - y0);
        primitive.edgeB[1] = sign * (x0 - x2);
        primitive.edgeC[1] = 0;
        primitive.edgeA[2] = -primitive.edgeA[0] - primitive.edgeA[1];
        primitive.edgeB[2] = -primitive.edgeB[0] - primitive.edgeB[1];
        primitive.edgeC[2] = sign * area;
    }

    // A centre exactly on an edge counts for left edges (inside is towards +x)
    // and top edges (horizontal, inside is towards +y) only.
    for (int i = 0; i < 3; ++i)
    {
        primitive.ownsEdge[i] = primitive.edgeA[i] > 0 || (primitive.edgeA[i] == 0 && primitive.edgeB[i] > 0);
        primitive.invWa[i] = wa[i] != 0.0f ? 1.0f / wa[i] : 0.0f;
    }

    // value = a0 * w0 + a1 * w1 + a2 * w2 with w2 = 1 - w0 - w1 is a plane.
    auto plane = [&](float a0, float a1, float a2)
    {
        PreparedPrimitive::Plane result;
        result.base = a2;
        result.dx = (a0 - a2) * wa[0] + (a1 - a2) * wa[1];
        result.dy = (a0 - a2) * wb[0] + (a1 - a2) * wb[1];
        return result;
    };
    primitive.red = plane(v0.r, v1.r, v2.r);
    primitive.green = plane(v0.g, v1.g, v2.g);
    primitive.blue = plane(v0.b, v1.b, v2.b);
    primitive.alpha = plane(v0.a, v1.a, v2.a);
    primitive.fog = plane(v0.fog, v1.fog, v2.fog);
    if (state.prim.fst)
    {
        primitive.texS = plane(v0.u, v1.u, v2.u);
        primitive.texT = plane(v0.v, v1.v, v2.v);
    }
    else
    {
        primitive.texS = plane(v0.s, v1.s, v2.s);
        primitive.texT = plane(v0.t, v1.t, v2.t);
        primitive.texQ = plane(v0.q, v1.q, v2.q);
    }
    primitive.zBase = v2.z;
    primitive.zDx = (v0.z - v2.z) * static_cast<double>(wa[0]) + (v1.z - v2.z) * static_cast<double>(wa[1]);
    primitive.zDy = (v0.z - v2.z) * static_cast<double>(wb[0]) + (v1.z - v2.z) * static_cast<double>(wb[1]);

    if (p.tme)
    {
        float lowU = 1.0e30f, lowV = 1.0e30f, highU = -1.0e30f, highV = -1.0e30f;
        for (const GSVertex &vertex : primitive.v)
        {
            float u, v;
            if (p.fst)
            {
                u = static_cast<float>(vertex.u) / 16.0f;
                v = static_cast<float>(vertex.v) / 16.0f;
            }
            else
            {
                const float q = std::fabs(vertex.q) > 1.0e-8f ? vertex.q : 1.0f;
                u = (vertex.s / q) * static_cast<float>(p.texW);
                v = (vertex.t / q) * static_cast<float>(p.texH);
            }
            lowU = std::min(lowU, u);
            highU = std::max(highU, u);
            lowV = std::min(lowV, v);
            highV = std::max(highV, v);
        }
        // Every pixel's coordinates lie between the vertices', give or take rounding.
        const float largest = std::max(std::max(std::fabs(lowU), std::fabs(highU)), std::max(std::fabs(lowV), std::fabs(highV)));
        p.setSampledCoordinates(lowU, lowV, highU, highV, 0.05f + 1.0e-5f * largest);
    }
    return true;
}

[[gnu::noinline]] bool GSCpuBackend::PrepareSprite(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive)
{
    const GSDrawState &state = batch.state;
    FastPipeline &p = primitive.pipeline;
    if (!p.setup(*this, state))
        return false;

    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const GSContext &ctx = state.context;

    // One way of the sprite: the pixels it covers, and how its texture is
    // laid over them.
    //
    // It covers what the GS covers: from the first whole pixel at or after
    // its smaller corner up to, not including, that pixel at its larger
    // one. A strip from 0 to 63.5 fills 64 columns; one from 0.5 to 64
    // leaves column 0 alone; one whose two corners round up to the same
    // pixel draws nothing.
    // Except at the top of a field buffer that is shown as whole frames
    // (m_fieldFbp): a game that draws for interlace sets the frame half a
    // line down for the other field, and there the half line is what the
    // whole frames are kept to be rid of. A sprite whose top lies part of
    // the way into row 0 starts at row 0, the rest of it moved up by as
    // much.
    //
    // Most sprites are a whole number of pixels with their texture texel
    // for texel, or with the half texel a game adds for the GS's filtering
    // at both corners; those have the texture's fractions dropped, and
    // each pixel reads the middle of its share of the texels.
    // The rest read what the GS reads: the texel coordinate of the pixel's
    // own place between the corners. (A game that halves its picture in
    // strips 15.75 pixels wide, to blur it, relies on that: the picture
    // comes back from each halving a texel off otherwise.)
    struct Way
    {
        int first = 0;        // the first pixel
        int count = 0;        // how many; none if the corners round to one pixel
        bool flipped = false; // the second vertex comes first
        bool exact = false;   // texel coordinates as the GS has them
        float inset = 0.0f;   // exact: from the first corner to the first pixel
        float extent = 1.0f;  // exact: pixels from corner to corner
    };
    auto wayOf = [&p](float from, float to, int offset, uint32_t texelFrom, uint32_t texelTo, bool across, bool intoWholeField)
    {
        Way way;
        // The corners in sixteenths of a pixel, as the GS has them.
        int a = static_cast<int>(std::lround(from * 16.0f)) - offset, b = static_cast<int>(std::lround(to * 16.0f)) - offset;
        way.flipped = a > b;
        if (way.flipped)
        {
            std::swap(a, b);
            std::swap(texelFrom, texelTo);
        }
        if (intoWholeField && !way.flipped && a > 0 && a < 16)
        {
            b -= a;
            a = 0;
        }
        way.first = (a + 15) >> 4;
        // (Both corners at one place has always drawn its one pixel here,
        // and tests draw single pixels that way.)
        way.count = a == b ? 1 : ((b + 15) >> 4) - way.first;
        if (way.count <= 0 || a == b || !p.tme)
            return way;
        const int extent = b - a;
        way.extent = static_cast<float>(extent) * 0.0625f;
        way.inset = static_cast<float>((way.first << 4) - a) * 0.0625f;
        const bool whole = (extent & 15) == 0;
        if (!p.fst)
        {
            way.exact = !whole;
            return way;
        }
        // Texel for texel but part of a pixel across, and filtered, is a
        // blur, which is that part of a pixel and nothing else: as the GS
        // has it, then.
        const bool level = whole && static_cast<int>(texelTo) - static_cast<int>(texelFrom) == extent;
        const bool blur = level && across && p.linear && (a & 15) != 0;
        way.exact = blur || !(whole && (level || ((texelFrom & 15u) == 8u && (texelTo & 15u) == 8u)));
        return way;
    };
    const bool intoWholeField = ctx.frame.fbp == m_fieldFbp && ctx.frame.fbw == m_fieldFbw;
    Way across = wayOf(v0.x, v1.x, static_cast<int>(ctx.xyoffset.ofx), v0.u, v1.u, true, false);
    const Way down = wayOf(v0.y, v1.y, static_cast<int>(ctx.xyoffset.ofy), v0.v, v1.v, false, intoWholeField);
    // A sprite of the flat layer made narrower: the same picture over fewer
    // pixels, so its sides stay where they fall, between pixels, and it
    // covers the pixels whose middles lie between them.
    float sideX0 = 0.0f, sideX1 = 0.0f;
    if (m_flatSprite)
    {
        const float offset = static_cast<float>(ctx.xyoffset.ofx) * 0.0625f;
        sideX0 = v0.x - offset;
        sideX1 = v1.x - offset;
        across = Way{};
        across.flipped = sideX0 > sideX1;
        if (across.flipped)
            std::swap(sideX0, sideX1);
        across.first = static_cast<int>(std::ceil(sideX0 - 0.5f));
        across.count = std::max(1, static_cast<int>(std::ceil(sideX1 - 0.5f)) - across.first);
    }

    // Which corner each vertex is at decides the direction the texture runs.
    const bool flipX = across.flipped;
    const bool flipY = down.flipped;
    const int x0 = across.first, y0 = down.first;
    const int spanX = across.count;
    const int spanY = down.count;
    if (spanX <= 0 || spanY <= 0)
        return true;
    const int lastX = x0 + spanX - 1;
    const int lastY = y0 + spanY - 1;
    if (lastX < p.scissorX0 || x0 > p.scissorX1 || lastY < p.scissorY0 || y0 > p.scissorY1)
        return true;

    primitive.sprite = true;
    primitive.v[0] = v0;
    primitive.v[1] = v1;
    primitive.minX = clampInt(x0, p.scissorX0, p.scissorX1);
    primitive.minY = clampInt(y0, p.scissorY0, p.scissorY1);
    primitive.maxX = clampInt(lastX, p.scissorX0, p.scissorX1);
    primitive.maxY = clampInt(lastY, p.scissorY0, p.scissorY1);
    primitive.originX = x0;
    primitive.originY = y0;
    primitive.spanX = static_cast<float>(spanX);
    primitive.spanY = static_cast<float>(spanY);
    primitive.placed = m_flatSprite;
    primitive.sideX0 = sideX0;
    primitive.sideX1 = sideX1;

    if (!p.tme)
        return true;

    // Texel coordinates at the two vertices.
    float tu0, tv0, tu1, tv1;
    if (p.fst)
    {
        tu0 = across.exact ? static_cast<float>(v0.u) * 0.0625f : static_cast<float>(v0.u >> 4);
        tv0 = down.exact ? static_cast<float>(v0.v) * 0.0625f : static_cast<float>(v0.v >> 4);
        tu1 = across.exact ? static_cast<float>(v1.u) * 0.0625f : static_cast<float>(v1.u >> 4);
        tv1 = down.exact ? static_cast<float>(v1.v) * 0.0625f : static_cast<float>(v1.v >> 4);
    }
    else
    {
        const float q0 = std::fabs(v0.q) > 1.0e-8f ? v0.q : 1.0f;
        const float q1 = std::fabs(v1.q) > 1.0e-8f ? v1.q : 1.0f;
        tu0 = (v0.s / q0) * static_cast<float>(p.texW);
        tv0 = (v0.t / q0) * static_cast<float>(p.texH);
        tu1 = (v1.s / q1) * static_cast<float>(p.texW);
        tv1 = (v1.t / q1) * static_cast<float>(p.texH);
    }
    // The texture runs from the first vertex to the second, wherever they are.
    // (The reference path maps the first vertex's coordinates to the top left
    // corner regardless, which un-mirrors a sprite drawn right to left.)
    if (flipX)
        std::swap(tu0, tu1);
    if (flipY)
        std::swap(tv0, tv1);
    // What follows takes a pixel to read the middle of its share of what
    // lies between these two; the GS has it read its own place.
    auto asRead = [](const Way &way, float &first, float &last)
    {
        if (!way.exact)
            return;
        const float step = (last - first) / way.extent;
        first += (way.inset - 0.5f) * step;
        last = first + static_cast<float>(way.count) * step;
    };
    asRead(across, tu0, tu1);
    asRead(down, tv0, tv1);
    if (primitive.placed)
    {
        // The texels lie from side to side; a pixel reads what its middle
        // is over. Filtered, the sides read the middles of the first and
        // last texels and nothing of the texels next to them, which are
        // another picture's (the letter beside it in the texture).
        if (p.linear && std::fabs(tu1 - tu0) > 1.0f)
        {
            const float half = tu1 > tu0 ? 0.5f : -0.5f;
            tu0 += half;
            tu1 -= half;
        }
        primitive.sideU0 = tu0;
        primitive.sideU1 = tu1;
        const float step = (tu1 - tu0) / std::max(sideX1 - sideX0, 0.0625f);
        tu0 += (static_cast<float>(across.first) - sideX0) * step;
        tu1 = tu0 + static_cast<float>(across.count) * step;
    }
    primitive.tu0 = tu0;
    primitive.tv0 = tv0;
    primitive.tu1 = tu1;
    primitive.tv1 = tv1;
    // The coordinates of the first and last pixel drawn, computed as
    // RasteriseRows does; the others lie between them.
    {
        const float stepU = (primitive.tu1 - primitive.tu0) / primitive.spanX;
        const float stepV = (primitive.tv1 - primitive.tv0) / primitive.spanY;
        const bool fst = p.fst;
        auto quantise = [fst](float coordinate)
        {
            return fst ? static_cast<float>(clampInt(static_cast<int>((coordinate * 16.0f) + 0.5f), 0, 0xFFFF)) * 0.0625f
                       : coordinate;
        };
        const float rowU = primitive.tu0 + (static_cast<float>(primitive.minX - primitive.originX) + 0.5f) * stepU;
        // (One put between pixels is drawn by a surface with more of them
        // from anywhere between its sides.)
        const float firstU = primitive.placed ? primitive.sideU0 : quantise(rowU);
        const float lastU = primitive.placed ? primitive.sideU1 : quantise(rowU + static_cast<float>(primitive.maxX - primitive.minX) * stepU);
        const float firstV = quantise(primitive.tv0 + (static_cast<float>(primitive.minY - primitive.originY) + 0.5f) * stepV);
        const float lastV = quantise(primitive.tv0 + (static_cast<float>(primitive.maxY - primitive.originY) + 0.5f) * stepV);
        // Fixed-point coordinates come out the same here as there; a divide
        // by Q may round differently.
        p.setSampledCoordinates(firstU, firstV, lastU, lastV, fst ? 0.0f : 1.0f / 64.0f);
    }
    return true;
}

// A line, as DrawLine draws it: the pixels of a Bresenham walk from the first
// vertex to the second, untextured.
bool GSCpuBackend::PrepareLine(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive)
{
    const GSDrawState &state = batch.state;
    FastPipeline &p = primitive.pipeline;
    if (!p.setup(*this, state))
        return false;
    p.tme = false;

    const GSVertex &v0 = batch.vertices[0];
    const GSVertex &v1 = batch.vertices[1];
    const GSContext &ctx = state.context;
    const int ofx = ctx.xyoffset.ofx >> 4;
    const int ofy = ctx.xyoffset.ofy >> 4;
    primitive.line = true;
    primitive.gouraud = state.prim.iip;
    primitive.v[0] = v0;
    primitive.v[1] = v1;
    primitive.lineX0 = static_cast<int>(v0.x) - ofx;
    primitive.lineY0 = static_cast<int>(v0.y) - ofy;
    primitive.lineX1 = static_cast<int>(v1.x) - ofx;
    primitive.lineY1 = static_cast<int>(v1.y) - ofy;
    const int left = std::min(primitive.lineX0, primitive.lineX1), right = std::max(primitive.lineX0, primitive.lineX1);
    const int top = std::min(primitive.lineY0, primitive.lineY1), bottom = std::max(primitive.lineY0, primitive.lineY1);
    if (right < p.scissorX0 || left > p.scissorX1 || bottom < p.scissorY0 || top > p.scissorY1)
        return true; // nothing of it is inside the scissor rectangle
    primitive.minX = clampInt(left, p.scissorX0, p.scissorX1);
    primitive.maxX = clampInt(right, p.scissorX0, p.scissorX1);
    primitive.minY = clampInt(top, p.scissorY0, p.scissorY1);
    primitive.maxY = clampInt(bottom, p.scissorY0, p.scissorY1);
    return true;
}

// Draws rows yFirst..yLast of a prepared primitive. Touches only those rows of
// the targets, so different rows can be drawn on different threads.
void GSCpuBackend::Rasterise(const PreparedPrimitive &primitive, int yFirst, int yLast)
{
    if (rasterClassStatsWanted()) [[unlikely]]
    {
        const FastPipeline &p = primitive.pipeline;
        const uint32_t key = (primitive.sprite ? 1u : 0u) | (p.tme ? 2u : 0u) | (p.tme && p.linear ? 4u : 0u) | (p.decoded ? 8u : 0u) |
                             (p.fge ? 16u : 0u) | (p.abe ? 32u : 0u) | (p.alphaTest ? 64u : 0u) | (static_cast<uint32_t>(p.ztst & 3u) << 7) |
                             (p.zmask ? 0x200u : 0u) | (p.tme && p.fst ? 0x400u : 0u) | (primitive.gouraud ? 0x800u : 0u) |
                             (p.tme ? static_cast<uint32_t>(p.tfx & 3u) << 12 : 0u) | (p.tme && p.tcc ? 0x4000u : 0u) |
                             (p.tme ? static_cast<uint32_t>(p.texKind) << 15 : 0u) | (static_cast<uint32_t>(p.frameKind) << 18) |
                             (static_cast<uint32_t>(p.depthKind) << 20) | (p.date ? 0x400000u : 0u) | (p.fbmsk != 0u ? 0x800000u : 0u) |
                             (p.tme && p.textureIsTarget ? 0x1000000u : 0u);
        RasterTally tally;
        const auto start = std::chrono::steady_clock::now();
        RasteriseRows(primitive, yFirst, yLast, &tally);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        addRasterClassSample(key, static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
                             tally.pixels, tally.rows, tally.blocks);
        return;
    }
    RasteriseRows(primitive, yFirst, yLast, nullptr);
}

void GSCpuBackend::RasteriseRows(const PreparedPrimitive &primitive, int yFirst, int yLast, RasterTally *tally)
{
    if (primitive.blit)
    {
        BlitRows(primitive, yFirst, yLast);
        return;
    }
    const FastPipeline &p = primitive.pipeline;
    if (primitive.line)
    {
        // The walk is the reference's; only the pixels on these rows are written.
        const GSVertex &v0 = primitive.v[0];
        const GSVertex &v1 = primitive.v[1];
        int x0 = primitive.lineX0, y0 = primitive.lineY0;
        const int x1 = primitive.lineX1, y1 = primitive.lineY1;
        const int dx = std::abs(x1 - x0);
        const int dy = -std::abs(y1 - y0);
        const int sx = (x0 < x1) ? 1 : -1;
        const int sy = (y0 < y1) ? 1 : -1;
        int err = dx + dy;
        int totalSteps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
        if (totalSteps == 0)
            totalSteps = 1;
        for (int step = 0;; ++step)
        {
            if (y0 >= yFirst && y0 <= yLast && x0 >= p.scissorX0 && x0 <= p.scissorX1 && y0 >= p.scissorY0 && y0 <= p.scissorY1)
            {
                const float t = static_cast<float>(step) / static_cast<float>(totalSteps);
                int r = v1.r, g = v1.g, b = v1.b, a = v1.a;
                if (primitive.gouraud)
                {
                    r = clampU8(static_cast<int>(v0.r + (v1.r - v0.r) * t));
                    g = clampU8(static_cast<int>(v0.g + (v1.g - v0.g) * t));
                    b = clampU8(static_cast<int>(v0.b + (v1.b - v0.b) * t));
                    a = clampU8(static_cast<int>(v0.a + (v1.a - v0.a) * t));
                }
                const double z = (v0.z + (v1.z - v0.z) * t);
                const int fog = clampU8(static_cast<int>(v0.fog + (v1.fog - v0.fog) * t));
                p.write(x0, FastPipeline::rowOf(p.frame, y0), FastPipeline::rowOf(p.depth, y0), gsDepthBits(z), r, g, b, a, fog);
                if (tally)
                    ++tally->pixels;
            }
            if (x0 == x1 && y0 == y1)
                break;
            const int e2 = 2 * err;
            if (e2 >= dy)
            {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx)
            {
                err += dx;
                y0 += sy;
            }
        }
        return;
    }
    // A primitive that samples what it is drawing needs each pixel stored
    // before the next is sampled. PS2X_GS_SCALAR=1 draws everything that way.
    static const bool scalarOnly = []
    {
        const char *value = std::getenv("PS2X_GS_SCALAR");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }();
    if (scalarOnly || pixelProbe().set || (p.tme && p.textureIsTarget))
    {
        RasteriseRowsScalar(primitive, yFirst, yLast, tally);
        return;
    }

    const GSVertex &v1 = primitive.v[1];
    PixelBlock block;

    if (primitive.sprite)
    {
        if (tally)
        {
            const uint64_t rows = static_cast<uint64_t>(yLast - yFirst + 1);
            const uint64_t width = static_cast<uint64_t>(primitive.maxX - primitive.minX + 1);
            tally->pixels += rows * width;
            tally->rows += rows;
            tally->blocks += rows * ((width + kLanes - 1u) / kLanes);
        }
        for (int i = 0; i < kLanes; ++i)
        {
            block.dx[i] = 0.0f;
            block.z[i] = gsDepthBits(v1.z);
            block.r[i] = v1.r;
            block.g[i] = v1.g;
            block.b[i] = v1.b;
            block.a[i] = v1.a;
            block.fog[i] = v1.fog;
            block.texU[i] = 0.0f;
            block.texV[i] = 0.0f;
        }
        const float stepU = p.tme ? (primitive.tu1 - primitive.tu0) / primitive.spanX : 0.0f;
        const float stepV = p.tme ? (primitive.tv1 - primitive.tv0) / primitive.spanY : 0.0f;
        const bool fst = p.fst;
        // With FST the coordinates are 12.4 fixed point, as the reference rounds them.
        auto quantise = [fst](float coordinate)
        {
            return fst ? static_cast<float>(clampInt(static_cast<int>((coordinate * 16.0f) + 0.5f), 0, 0xFFFF)) * 0.0625f
                       : coordinate;
        };
        const float rowU = primitive.tu0 + (static_cast<float>(primitive.minX - primitive.originX) + 0.5f) * stepU;
        for (int y = yFirst; y <= yLast; ++y)
        {
            const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
            const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);
            if (p.tme)
            {
                const float texV = quantise(primitive.tv0 + (static_cast<float>(y - primitive.originY) + 0.5f) * stepV);
                for (int i = 0; i < kLanes; ++i)
                    block.texV[i] = texV;
            }
            for (int x = primitive.minX; x <= primitive.maxX; x += kLanes)
            {
                if (p.tme)
                {
                    const int column = x - primitive.minX;
                    for (int i = 0; i < kLanes; ++i)
                        block.texU[i] = quantise(rowU + static_cast<float>(column + i) * stepU);
                }
                p.shade(block, x, std::min(kLanes, primitive.maxX - x + 1), frameRow, depthRow);
            }
        }
        return;
    }

    const GSVertex &v2 = primitive.v[2];
    const float *wa = primitive.wa, *wb = primitive.wb, *wc = primitive.wc, *invWa = primitive.invWa;
    const bool *ownsEdge = primitive.ownsEdge;
    const float fx2 = primitive.fx2, fy2 = primitive.fy2;
    const int minX = primitive.minX, maxX = primitive.maxX;

    const bool gouraud = primitive.gouraud;
    const bool textured = p.tme, fst = p.fst, fogged = p.fge;
    const float texWf = static_cast<float>(p.texW);
    const float texHf = static_cast<float>(p.texH);
    const float stepR = primitive.red.dx, stepG = primitive.green.dx, stepB = primitive.blue.dx, stepA = primitive.alpha.dx;
    const float stepFog = primitive.fog.dx;
    const float stepS = primitive.texS.dx, stepT = primitive.texT.dx, stepQ = primitive.texQ.dx;
    const double stepZ = primitive.zDx;
    for (int i = 0; i < kLanes; ++i)
    {
        block.r[i] = v2.r;
        block.g[i] = v2.g;
        block.b[i] = v2.b;
        block.a[i] = v2.a;
        block.fog[i] = 0;
        block.texU[i] = 0.0f;
        block.texV[i] = 0.0f;
    }

    for (int y = yFirst; y <= yLast; ++y)
    {
        const float dy = (static_cast<float>(y) + 0.5f) - fy2;

        // The pixels of this row whose centres are inside all three edges.
        float rowW[3];
        int64_t rowEdge[3];
        const int64_t edgeDy = static_cast<int64_t>(y) * 16 + 8 - primitive.y2Sixteenths;
        float lo = static_cast<float>(minX);
        float hi = static_cast<float>(maxX);
        bool empty = false;
        for (int i = 0; i < 3; ++i)
        {
            rowW[i] = wb[i] * dy + wc[i]; // weight at px = fx2
            // Solve w_i = 0 for the pixel index, a pixel generous either way.
            rowEdge[i] = primitive.edgeB[i] * edgeDy + primitive.edgeC[i];
            if (primitive.edgeA[i] > 0)
                lo = std::max(lo, fx2 - (rowW[i] * invWa[i]) - 1.5f);
            else if (primitive.edgeA[i] < 0)
                hi = std::min(hi, fx2 - (rowW[i] * invWa[i]) + 0.5f);
            else if (rowEdge[i] < 0 || (rowEdge[i] == 0 && !ownsEdge[i]))
                empty = true;
        }
        if (empty || !(lo <= hi))
            continue;

        int xStart = std::max(minX, static_cast<int>(std::floor(lo)));
        int xEnd = std::min(maxX, static_cast<int>(std::ceil(hi)));
        // Exactly, in integers (see PreparedPrimitive::edgeA).
        auto inside = [&](int x)
        {
            const int64_t edgeDx = static_cast<int64_t>(x) * 16 + 8 - primitive.x2Sixteenths;
            for (int i = 0; i < 3; ++i)
            {
                const int64_t edge = primitive.edgeA[i] * edgeDx + rowEdge[i];
                if (edge < 0 || (edge == 0 && !ownsEdge[i]))
                    return false;
            }
            return true;
        };
        // Tighten the generous bounds to the first and last covered pixel.
        while (xStart <= xEnd && !inside(xStart))
            ++xStart;
        while (xEnd >= xStart && !inside(xEnd))
            --xEnd;
        if (xStart > xEnd)
            continue;
        if (tally)
        {
            const uint64_t width = static_cast<uint64_t>(xEnd - xStart + 1);
            tally->pixels += width;
            tally->rows += 1u;
            tally->blocks += (width + kLanes - 1u) / kLanes;
        }

        const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
        const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);

        // Attribute values on this row at dx = 0 (vertex 2's column).
        auto onRow = [&](const PreparedPrimitive::Plane &plane)
        {
            return plane.base + plane.dy * dy;
        };
        const float rowR = onRow(primitive.red), rowG = onRow(primitive.green), rowB = onRow(primitive.blue);
        const float rowA = onRow(primitive.alpha), rowFog = onRow(primitive.fog);
        const float rowS = onRow(primitive.texS), rowT = onRow(primitive.texT), rowQ = onRow(primitive.texQ);
        const double rowZ = primitive.zBase + primitive.zDy * static_cast<double>(dy);

        for (int x = xStart; x <= xEnd; x += kLanes)
        {
            for (int i = 0; i < kLanes; ++i)
                block.dx[i] = (static_cast<float>(x + i) + 0.5f) - fx2;
            for (int i = 0; i < kLanes; ++i)
                block.z[i] = gsDepthBits(rowZ + stepZ * static_cast<double>(block.dx[i]) + 0.5);
            if (gouraud)
            {
                for (int i = 0; i < kLanes; ++i)
                {
                    block.r[i] = clampU8(static_cast<int>(rowR + stepR * block.dx[i]));
                    block.g[i] = clampU8(static_cast<int>(rowG + stepG * block.dx[i]));
                    block.b[i] = clampU8(static_cast<int>(rowB + stepB * block.dx[i]));
                    block.a[i] = clampU8(static_cast<int>(rowA + stepA * block.dx[i]));
                }
            }
            if (textured)
            {
                if (fst)
                {
                    for (int i = 0; i < kLanes; ++i)
                    {
                        block.texU[i] = static_cast<float>(static_cast<uint16_t>(rowS + stepS * block.dx[i])) * 0.0625f;
                        block.texV[i] = static_cast<float>(static_cast<uint16_t>(rowT + stepT * block.dx[i])) * 0.0625f;
                    }
                }
                else
                {
                    // S, T and Q are interpolated; the divide comes after.
                    for (int i = 0; i < kLanes; ++i)
                    {
                        float q = rowQ + stepQ * block.dx[i];
                        if (!(std::fabs(q) > 1.0e-8f))
                            q = 1.0f;
                        const float invQ = 1.0f / q;
                        block.texU[i] = (rowS + stepS * block.dx[i]) * invQ * texWf;
                        block.texV[i] = (rowT + stepT * block.dx[i]) * invQ * texHf;
                    }
                }
            }
            if (fogged)
            {
                for (int i = 0; i < kLanes; ++i)
                    block.fog[i] = clampU8(static_cast<int>(rowFog + stepFog * block.dx[i]));
            }
            p.shade(block, x, std::min(kLanes, xEnd - x + 1), frameRow, depthRow);
        }
    }
}

// One pixel at a time, each stored before the next is sampled.
void GSCpuBackend::RasteriseRowsScalar(const PreparedPrimitive &primitive, int yFirst, int yLast, RasterTally *tally)
{
    const FastPipeline &p = primitive.pipeline;
    const GSVertex &v0 = primitive.v[0];
    const GSVertex &v1 = primitive.v[1];
    if (tally && primitive.sprite)
    {
        const uint64_t rows = static_cast<uint64_t>(yLast - yFirst + 1);
        const uint64_t width = static_cast<uint64_t>(primitive.maxX - primitive.minX + 1);
        tally->pixels += rows * width;
        tally->rows += rows;
        tally->blocks += rows * ((width + kLanes - 1u) / kLanes);
    }

    if (primitive.sprite)
    {
        const uint32_t z = gsDepthBits(v1.z);
        const int r = v1.r, g = v1.g, b = v1.b, a = v1.a;
        const int fog = v1.fog;
        // PS2X_GS_PROBE: the sprite's pixel there. The loops that report
        // are apart from the ones that draw and are entered only when the
        // probed pixel is among the rows and columns of this call, so a
        // sprite drawn without a probe, or away from it, costs what it did.
        PixelProbe &probe = pixelProbe();
        const bool probedHere = probe.set && probe.x >= primitive.minX && probe.x <= primitive.maxX && probe.y >= yFirst &&
                                probe.y <= yLast;
        const auto probedWrite = [&](int x, int y, const FastPipeline::Row &frameRow, const FastPipeline::Row &depthRow, float texU,
                                     float texV, uint32_t texel, int pr, int pg, int pb, int pa)
        {
            const bool probed = probe.set && x == probe.x && y == probe.y && probe.left.load(std::memory_order_relaxed) > 0 &&
                                probe.left.fetch_sub(1) > 0;
            if (!probed) [[likely]]
            {
                p.write(x, frameRow, depthRow, z, pr, pg, pb, pa, fog);
                return;
            }
            const uint32_t frameUnit = FastPipeline::unitIn(p.frame, frameRow, x);
            const uint32_t depthUnit = FastPipeline::unitIn(p.depth, depthRow, x);
            const uint32_t stored = p.depthKind == DepthKind::Z16 ? p.tread16(depthUnit)
                                    : p.depthKind == DepthKind::Z24 ? p.tread32(depthUnit) & 0x00FFFFFFu
                                                                    : p.tread32(depthUnit);
            const uint32_t before = p.tread32(frameUnit);
            p.write(x, frameRow, depthRow, z, pr, pg, pb, pa, fog);
            std::fprintf(stderr,
                         "[probe] fbp=0x%x sprite pixels (%d,%d)-(%d,%d) corners (%.4f,%.4f) (%.4f,%.4f) rgba %d,%d,%d,%d"
                         " | tme=%d fst=%d tfx=%u tcc=%d psm=0x%x tbp=0x%x tbw=%u %dx%d wrap=%u,%u region u %d,%d v %d,%d texa=%u/%d/%u copy=%d own=%d linear=%d cpsm=0x%x csm=%u csa=%u uv=%.4f,%.4f texel=%08x"
                         " | out %d,%d,%d,%d fog=%d/%d abe=%d pabe=%d %u%u%u%u fix=%u fba=%d atest=%d:%u/%u/%u date=%d/%d ztst=%u zmsk=%d z=%u depth=%u fpsm=0x%x fbmsk=0x%x | %08x -> %08x\n",
                         static_cast<unsigned>(p.frame.basePage), primitive.minX, primitive.minY, primitive.maxX, primitive.maxY,
                         v0.x, v0.y, v1.x, v1.y, r, g, b, a, p.tme ? 1 : 0, p.tme && p.fst ? 1 : 0, static_cast<unsigned>(p.tfx),
                         p.tcc ? 1 : 0, static_cast<unsigned>(p.texPsm), p.tbp0, p.tbw, p.texW, p.texH,
                         static_cast<unsigned>(p.wrapU), static_cast<unsigned>(p.wrapV), p.minU, p.maxU, p.minV, p.maxV,
                         static_cast<unsigned>(p.texa.ta0), p.texa.aem ? 1 : 0, static_cast<unsigned>(p.texa.ta1),
                         p.decoded != nullptr ? 1 : 0, p.tme && p.textureIsTarget ? 1 : 0, p.tme && p.linear ? 1 : 0,
                         static_cast<unsigned>(p.cpsm), static_cast<unsigned>(p.csm), static_cast<unsigned>(p.csa), texU, texV,
                         texel, pr, pg, pb, pa, fog, p.fge ? 1 : 0, p.abe ? 1 : 0, p.pabe ? 1 : 0, static_cast<unsigned>(p.asel),
                         static_cast<unsigned>(p.bsel), static_cast<unsigned>(p.csel), static_cast<unsigned>(p.dsel),
                         static_cast<unsigned>(p.fix), p.fba ? 1 : 0, p.alphaTest ? 1 : 0, static_cast<unsigned>(p.atst),
                         static_cast<unsigned>(p.aref), static_cast<unsigned>(p.afail), p.date ? 1 : 0, p.datm ? 1 : 0,
                         static_cast<unsigned>(p.ztst), p.zmask ? 1 : 0, z, stored, static_cast<unsigned>(p.framePsm), p.fbmsk,
                         before, p.tread32(frameUnit));
        };
        if (!p.tme)
        {
            if (probedHere)
            {
                for (int y = yFirst; y <= yLast; ++y)
                {
                    const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
                    const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);
                    for (int x = primitive.minX; x <= primitive.maxX; ++x)
                        probedWrite(x, y, frameRow, depthRow, 0.0f, 0.0f, 0u, r, g, b, a);
                }
                return;
            }
            for (int y = yFirst; y <= yLast; ++y)
            {
                const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
                const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);
                for (int x = primitive.minX; x <= primitive.maxX; ++x)
                    p.write(x, frameRow, depthRow, z, r, g, b, a, fog);
            }
            return;
        }

        // Texel coordinates step evenly across the sprite; with FST they are
        // 12.4 fixed point, as the reference rounds them.
        const float stepU = (primitive.tu1 - primitive.tu0) / primitive.spanX;
        const float stepV = (primitive.tv1 - primitive.tv0) / primitive.spanY;
        auto quantise = [&](float coordinate)
        {
            return p.fst ? static_cast<float>(clampInt(static_cast<int>((coordinate * 16.0f) + 0.5f), 0, 0xFFFF)) * 0.0625f
                         : coordinate;
        };
        // A sprite that blurs the frame into itself is 229,000 pixels of
        // this once or twice a frame, one thread's work with the rest of
        // the pool waiting for it. For that state the loop below is
        // sample(), combine() and write() with what they ask of the
        // pipeline for every pixel asked once: the texel rows found a row
        // at a time (sampleInRows), MODULATE, the frame read, the depth
        // test, the blend and the store. The pixels are the same and in the
        // same order, each stored before the next is sampled.
        if (p.samplesInRows() && p.blendsTestedInto32() && !probe.set)
        {
            const bool tcc = p.tcc, fba = p.fba, greaterOrEqual = p.ztst == 2u;
            const DepthKind depthKind = p.depthKind;
            const int csel = p.csel, fix = p.fix;
            const int maskAS = p.maskAS, maskAD = p.maskAD, maskBS = p.maskBS, maskBD = p.maskBD, maskDS = p.maskDS, maskDD = p.maskDD;
            for (int y = yFirst; y <= yLast; ++y)
            {
                const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
                const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);
                const float texV = quantise(primitive.tv0 + (static_cast<float>(y - primitive.originY) + 0.5f) * stepV);
                const float rowU = primitive.tu0 + (static_cast<float>(primitive.minX - primitive.originX) + 0.5f) * stepU;
                const FastPipeline::TexelRows rows = p.texelRows(texV);
                for (int x = primitive.minX; x <= primitive.maxX; ++x)
                {
                    const float texU = quantise(rowU + static_cast<float>(x - primitive.minX) * stepU);
                    const uint32_t texelColor = p.sampleInRows(texU, rows);

                    // combine(), MODULATE.
                    const int tr = static_cast<int>(texelColor & 0xFFu);
                    const int tg = static_cast<int>((texelColor >> 8) & 0xFFu);
                    const int tb = static_cast<int>((texelColor >> 16) & 0xFFu);
                    const int ta = static_cast<int>(texelColor >> 24);
                    int pr = std::min((tr * r) >> 7, 255);
                    int pg = std::min((tg * g) >> 7, 255);
                    int pb = std::min((tb * b) >> 7, 255);
                    int pa = tcc ? std::min((ta * a) >> 7, 255) : a;

                    // write(): the frame's pixel, the depth test, the blend, the store.
                    const uint32_t frameUnit = FastPipeline::unitIn(p.frame, frameRow, x);
                    const uint32_t frameRgba = p.tread32(frameUnit);
                    const uint32_t depthUnit = FastPipeline::unitIn(p.depth, depthRow, x);
                    uint32_t stored = 0u;
                    switch (depthKind)
                    {
                    case DepthKind::Z32:
                        stored = p.tread32(depthUnit);
                        break;
                    case DepthKind::Z24:
                        stored = p.tread32(depthUnit) & 0x00FFFFFFu;
                        break;
                    case DepthKind::Z16:
                        stored = p.tread16(depthUnit);
                        break;
                    }
                    if (greaterOrEqual ? z < stored : z <= stored)
                        continue;

                    const int dr = static_cast<int>(frameRgba & 0xFFu);
                    const int dg = static_cast<int>((frameRgba >> 8) & 0xFFu);
                    const int db = static_cast<int>((frameRgba >> 16) & 0xFFu);
                    const int da = static_cast<int>(frameRgba >> 24);
                    const int alpha = csel == 0 ? pa : (csel == 1 ? da : fix);
                    const auto blend = [&](int source, int dest)
                    {
                        const int difference = ((source & maskAS) | (dest & maskAD)) - ((source & maskBS) | (dest & maskBD));
                        return clampU8(((difference * alpha) >> 7) + ((source & maskDS) | (dest & maskDD)));
                    };
                    pr = blend(pr, dr);
                    pg = blend(pg, dg);
                    pb = blend(pb, db);
                    if (fba)
                        pa |= 0x80;
                    p.twrite32(frameUnit, static_cast<uint32_t>(pr & 0xFF) | (static_cast<uint32_t>(pg & 0xFF) << 8) |
                                              (static_cast<uint32_t>(pb & 0xFF) << 16) | (static_cast<uint32_t>(pa & 0xFF) << 24));
                }
            }
            return;
        }
        if (probedHere)
        {
            for (int y = yFirst; y <= yLast; ++y)
            {
                const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
                const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);
                const float texV = quantise(primitive.tv0 + (static_cast<float>(y - primitive.originY) + 0.5f) * stepV);
                const float rowU = primitive.tu0 + (static_cast<float>(primitive.minX - primitive.originX) + 0.5f) * stepU;
                for (int x = primitive.minX; x <= primitive.maxX; ++x)
                {
                    const float texU = quantise(rowU + static_cast<float>(x - primitive.minX) * stepU);
                    int pr = r, pg = g, pb = b, pa = a;
                    const uint32_t texel = p.sample(texU, texV);
                    p.combine(texel, pr, pg, pb, pa);
                    probedWrite(x, y, frameRow, depthRow, texU, texV, texel, pr, pg, pb, pa);
                }
            }
            return;
        }
        for (int y = yFirst; y <= yLast; ++y)
        {
            const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
            const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);
            const float texV = quantise(primitive.tv0 + (static_cast<float>(y - primitive.originY) + 0.5f) * stepV);
            const float rowU = primitive.tu0 + (static_cast<float>(primitive.minX - primitive.originX) + 0.5f) * stepU;
            for (int x = primitive.minX; x <= primitive.maxX; ++x)
            {
                const float texU = quantise(rowU + static_cast<float>(x - primitive.minX) * stepU);
                int pr = r, pg = g, pb = b, pa = a;
                p.combine(p.sample(texU, texV), pr, pg, pb, pa);
                p.write(x, frameRow, depthRow, z, pr, pg, pb, pa, fog);
            }
        }
        return;
    }

    const GSVertex &v2 = primitive.v[2];
    const float *wa = primitive.wa, *wb = primitive.wb, *wc = primitive.wc;
    const bool *ownsEdge = primitive.ownsEdge;
    const float fx2 = primitive.fx2, fy2 = primitive.fy2;
    const int minX = primitive.minX, maxX = primitive.maxX;

    const bool gouraud = primitive.gouraud;
    const float texWf = static_cast<float>(p.texW);
    const float texHf = static_cast<float>(p.texH);
    const int flatR = v2.r, flatG = v2.g, flatB = v2.b, flatA = v2.a;

    for (int y = yFirst; y <= yLast; ++y)
    {
        const float dy = (static_cast<float>(y) + 0.5f) - fy2;

        // The pixels of this row whose centres are inside all three edges.
        float rowW[3];
        int64_t rowEdge[3];
        const int64_t edgeDy = static_cast<int64_t>(y) * 16 + 8 - primitive.y2Sixteenths;
        float lo = static_cast<float>(minX);
        float hi = static_cast<float>(maxX);
        bool empty = false;
        for (int i = 0; i < 3; ++i)
        {
            rowW[i] = wb[i] * dy + wc[i]; // weight at px = fx2
            // Solve w_i = 0 for the pixel index, a pixel generous either way.
            rowEdge[i] = primitive.edgeB[i] * edgeDy + primitive.edgeC[i];
            if (primitive.edgeA[i] > 0)
                lo = std::max(lo, fx2 - (rowW[i] / wa[i]) - 1.5f);
            else if (primitive.edgeA[i] < 0)
                hi = std::min(hi, fx2 - (rowW[i] / wa[i]) + 0.5f);
            else if (rowEdge[i] < 0 || (rowEdge[i] == 0 && !ownsEdge[i]))
                empty = true;
        }
        if (empty || !(lo <= hi))
            continue;

        int xStart = std::max(minX, static_cast<int>(std::floor(lo)));
        int xEnd = std::min(maxX, static_cast<int>(std::ceil(hi)));
        // Exactly, in integers (see PreparedPrimitive::edgeA).
        auto inside = [&](int x)
        {
            const int64_t edgeDx = static_cast<int64_t>(x) * 16 + 8 - primitive.x2Sixteenths;
            for (int i = 0; i < 3; ++i)
            {
                const int64_t edge = primitive.edgeA[i] * edgeDx + rowEdge[i];
                if (edge < 0 || (edge == 0 && !ownsEdge[i]))
                    return false;
            }
            return true;
        };
        // Tighten the generous bounds to the first and last covered pixel.
        while (xStart <= xEnd && !inside(xStart))
            ++xStart;
        while (xEnd >= xStart && !inside(xEnd))
            --xEnd;
        if (xStart > xEnd)
            continue;

        if (tally)
        {
            const uint64_t width = static_cast<uint64_t>(xEnd - xStart + 1);
            tally->pixels += width;
            tally->rows += 1u;
            tally->blocks += (width + kLanes - 1u) / kLanes;
        }

        const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
        const FastPipeline::Row depthRow = FastPipeline::rowOf(p.depth, y);

        // Attribute values on this row at dx = 0 (vertex 2's column).
        auto onRow = [&](const PreparedPrimitive::Plane &plane)
        {
            return plane.base + plane.dy * dy;
        };
        const float rowR = onRow(primitive.red), rowG = onRow(primitive.green), rowB = onRow(primitive.blue);
        const float rowA = onRow(primitive.alpha), rowFog = onRow(primitive.fog);
        const float rowS = onRow(primitive.texS), rowT = onRow(primitive.texT), rowQ = onRow(primitive.texQ);
        const double rowZ = primitive.zBase + primitive.zDy * static_cast<double>(dy);

        for (int x = xStart; x <= xEnd; ++x)
        {
            const float dx = (static_cast<float>(x) + 0.5f) - fx2;
            const double z = rowZ + primitive.zDx * static_cast<double>(dx);

            int r, g, b, a;
            if (gouraud)
            {
                r = clampU8(static_cast<int>(rowR + primitive.red.dx * dx));
                g = clampU8(static_cast<int>(rowG + primitive.green.dx * dx));
                b = clampU8(static_cast<int>(rowB + primitive.blue.dx * dx));
                a = clampU8(static_cast<int>(rowA + primitive.alpha.dx * dx));
            }
            else
            {
                r = flatR;
                g = flatG;
                b = flatB;
                a = flatA;
            }

            // For PS2X_GS_PROBE.
            const int vertexR = r, vertexG = g, vertexB = b, vertexA = a;
            float probeU = 0.0f, probeV = 0.0f;
            uint32_t probeTexel = 0u;

            if (p.tme)
            {
                float texU, texV;
                if (p.fst)
                {
                    texU = static_cast<float>(static_cast<uint16_t>(rowS + primitive.texS.dx * dx)) * 0.0625f;
                    texV = static_cast<float>(static_cast<uint16_t>(rowT + primitive.texT.dx * dx)) * 0.0625f;
                }
                else
                {
                    // S, T and Q are interpolated; the divide comes after.
                    float q = rowQ + primitive.texQ.dx * dx;
                    if (!(std::fabs(q) > 1.0e-8f))
                        q = 1.0f;
                    const float invQ = 1.0f / q;
                    texU = (rowS + primitive.texS.dx * dx) * invQ * texWf;
                    texV = (rowT + primitive.texT.dx * dx) * invQ * texHf;
                }
                probeU = texU;
                probeV = texV;
                probeTexel = p.sample(texU, texV);
                p.combine(probeTexel, r, g, b, a);
            }

            const int fog = p.fge ? clampU8(static_cast<int>(rowFog + primitive.fog.dx * dx)) : 0;
            PixelProbe &probe = pixelProbe();
            const bool probed = probe.set && x == probe.x && y == probe.y && probe.left.load(std::memory_order_relaxed) > 0 &&
                                probe.left.fetch_sub(1) > 0;
            const uint32_t before = probed ? p.tread32(FastPipeline::unitIn(p.frame, frameRow, x)) : 0u;
            p.write(x, frameRow, depthRow, gsDepthBits(z + 0.5), r, g, b, a, fog);
            if (probed)
            {
                std::fprintf(stderr,
                             "[probe] fbp=0x%x tri (%.0f,%.0f rgba %u,%u,%u,%u) (%.0f,%.0f rgba %u,%u,%u,%u) (%.0f,%.0f rgba %u,%u,%u,%u) gouraud=%d colour %d,%d,%d,%d"
                             " | tme=%d tfx=%u tcc=%d psm=0x%x tbp=0x%x tbw=%u %dx%d copy=%d cpsm=0x%x csa=%u uv=%.1f,%.1f texel=%08x"
                             " | out %d,%d,%d,%d fog=%d/%d abe=%d %u%u%u%u fix=%u atest=%d:%u/%u/%u ztst=%u zmsk=%d z=%.0f fbmsk=0x%x | %08x -> %08x\n",
                             static_cast<unsigned>(p.frame.basePage), v0.x, v0.y, v0.r, v0.g, v0.b, v0.a, v1.x, v1.y, v1.r, v1.g,
                             v1.b, v1.a, v2.x, v2.y, v2.r, v2.g, v2.b, v2.a, gouraud ? 1 : 0, vertexR, vertexG, vertexB, vertexA,
                             p.tme ? 1 : 0, static_cast<unsigned>(p.tfx), p.tcc ? 1 : 0, static_cast<unsigned>(p.texPsm), p.tbp0, p.tbw,
                             p.texW, p.texH, p.decoded != nullptr ? 1 : 0, static_cast<unsigned>(p.cpsm), static_cast<unsigned>(p.csa),
                             probeU, probeV, probeTexel, r, g, b, a, fog, p.fge ? 1 : 0, p.abe ? 1 : 0, static_cast<unsigned>(p.asel),
                             static_cast<unsigned>(p.bsel), static_cast<unsigned>(p.csel), static_cast<unsigned>(p.dsel),
                             static_cast<unsigned>(p.fix), p.alphaTest ? 1 : 0, static_cast<unsigned>(p.atst), static_cast<unsigned>(p.aref),
                             static_cast<unsigned>(p.afail), static_cast<unsigned>(p.ztst), p.zmask ? 1 : 0, z, p.fbmsk, before,
                             p.tread32(FastPipeline::unitIn(p.frame, frameRow, x)));
            }
        }
    }
}

// Queues or draws one triangle or sprite. Returns false when the fast path
// cannot handle the state (nothing has been drawn then).
// --- The larger copy of the frame and depth buffers: see m_shadow -----------

int GSCpuBackend::ScaleSetting()
{
    // How many times 640 by 448: the number itself, or a screen's size
    // ("3840x2160"), as many times as a 16:9 picture 640 across takes to
    // be that sharp (6 there).
    static const int scale = []
    {
        const char *asked = ps2x::setting("PS2X_GS_SCALE", "display.resolution");
        int times = 1, across = 0, up = 0;
        if (asked && std::sscanf(asked, "%d%*[xX*]%d", &across, &up) == 2 && across > 0 && up > 0)
            times = std::max((across + 639) / 640, (up + 359) / 360);
        else if (asked)
            times = std::atoi(asked);
        return clampInt(times, 1, 8);
    }();
    return scale;
}

// Whether a buffer shown a field at a time is kept as whole frames
// (display.fields = whole, the default; "double" shows each field with its
// lines doubled, as the game left them).
bool GSCpuBackend::WholeFramesSetting()
{
    static const bool whole = []
    {
        const char *asked = ps2x::setting("PS2X_GS_FIELDS", "display.fields");
        return !asked || std::strcmp(asked, "double") != 0;
    }();
    return whole;
}

GSCpuBackend::SurfaceScale GSCpuBackend::ScaleOf(uint32_t fbp, uint32_t fbw) const
{
    const int n = std::max(m_scale, 1);
    return {n, fbp == m_fieldFbp && fbw == m_fieldFbw ? n * 2 : n};
}

GSMem::SurfaceLayout GSCpuBackend::ShadowLayout(const GSMem::SurfaceLayout &layout, SurfaceScale scale) const
{
    // Room for a copy twice as tall as it is wide of every page.
    const uint32_t n = static_cast<uint32_t>(std::max(m_scale, 1));
    GSMem::SurfaceLayout scaled = layout;
    scaled.basePage = layout.basePage * (2u * n * n);
    scaled.pagesPerRow = layout.pagesPerRow * static_cast<uint32_t>(scale.x);
    return scaled;
}

namespace
{
    // Tells one surface's use of a page from another's: where it starts,
    // how wide it is, how its pixels are arranged in a page (the same for a
    // 32-bit frame and a 24-bit one, which a game switches between), and
    // how large the copy is.
    inline uint64_t shadowKeyOf(const GSMem::SurfaceLayout &layout, int scaleX, int scaleY)
    {
        return (static_cast<uint64_t>(layout.basePage) << 44) ^ (static_cast<uint64_t>(layout.pagesPerRow) << 34) ^
               (static_cast<uint64_t>(layout.unitBits) << 28) ^ (static_cast<uint64_t>(layout.table[1]) << 14) ^
               static_cast<uint64_t>(layout.table[static_cast<size_t>(1) << layout.pageWidthShift]) ^
               (static_cast<uint64_t>(scaleX * 16 + scaleY) << 54) ^ (1ull << 63);
    }

    // fn(page, row, column) for each page pixels (x0, y0)..(x1, y1) of a
    // surface are in.
    template <typename Fn>
    inline void forEachPageOf(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, Fn &&fn)
    {
        const uint32_t firstColumn = static_cast<uint32_t>(std::max(x0, 0)) >> layout.pageWidthShift;
        const uint32_t lastColumn = static_cast<uint32_t>(std::max(x1, 0)) >> layout.pageWidthShift;
        const uint32_t firstRow = static_cast<uint32_t>(std::max(y0, 0)) >> layout.pageHeightShift;
        const uint32_t lastRow = static_cast<uint32_t>(std::max(y1, 0)) >> layout.pageHeightShift;
        for (uint32_t row = firstRow; row <= lastRow; ++row)
            for (uint32_t column = firstColumn; column <= lastColumn; ++column)
                fn((layout.basePage + row * layout.pagesPerRow + column) % kPageCount, row, column);
    }
}

bool GSCpuBackend::ShadowStale(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int x0, int y0, int x1, int y1) const
{
    const uint64_t key = shadowKeyOf(layout, scale.x, scale.y);
    bool stale = false;
    forEachPageOf(layout, x0, y0, x1, y1, [&](uint32_t page, uint32_t, uint32_t)
                  { stale = stale || m_shadowSerial[page] != m_pageSerial[page] || m_shadowKey[page] != key; });
    return stale;
}

// Fills the stale shadow pages of these pixels from VRAM. Nothing queued may
// still have those pages to write.
void GSCpuBackend::FillShadow(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int x0, int y0, int x1, int y1)
{
    if (!m_shadow || !layout.table || (layout.unitBits != 32u && layout.unitBits != 16u))
        return;
    const uint64_t key = shadowKeyOf(layout, scale.x, scale.y);
    const GSMem::SurfaceLayout scaled = ShadowLayout(layout, scale);
    const int pageWidth = 1 << layout.pageWidthShift, pageHeight = 1 << layout.pageHeightShift;
    const bool wide = layout.unitBits == 32u;
    forEachPageOf(layout, x0, y0, x1, y1, [&](uint32_t page, uint32_t row, uint32_t column)
                  {
                      if (m_shadowSerial[page] == m_pageSerial[page] && m_shadowKey[page] == key)
                          return;
                      for (int py = 0; py < pageHeight; ++py)
                      {
                          const int y = static_cast<int>(row) * pageHeight + py;
                          const FastPipeline::Row from = FastPipeline::rowOf(layout, y);
                          for (int j = 0; j < scale.y; ++j)
                          {
                              const FastPipeline::Row to = FastPipeline::rowOf(scaled, y * scale.y + j);
                              for (int px = 0; px < pageWidth; ++px)
                              {
                                  const int x = static_cast<int>(column) * pageWidth + px;
                                  const uint32_t unit = FastPipeline::unitIn(layout, from, x);
                                  if (wide)
                                  {
                                      const uint32_t value = read32(m_vram, unit);
                                      for (int i = 0; i < scale.x; ++i)
                                          std::memcpy(m_shadow.get() + ((FastPipeline::unitIn(scaled, to, x * scale.x + i) * 4u) & (m_shadowMask - 3u)),
                                                      &value, sizeof(value));
                                  }
                                  else
                                  {
                                      const uint16_t value = static_cast<uint16_t>(read16(m_vram, unit));
                                      for (int i = 0; i < scale.x; ++i)
                                          std::memcpy(m_shadow.get() + ((FastPipeline::unitIn(scaled, to, x * scale.x + i) * 2u) & (m_shadowMask - 1u)),
                                                      &value, sizeof(value));
                                  }
                              }
                          }
                      }
                      m_shadowSerial[page] = m_pageSerial[page];
                      m_shadowKey[page] = key;
                  });
}

// The pages were just marked written for a primitive that is drawn into the
// shadow as well: they stay good.
void GSCpuBackend::MarkShadowDrawn(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int x0, int y0, int x1, int y1)
{
    const uint64_t key = shadowKeyOf(layout, scale.x, scale.y);
    forEachPageOf(layout, x0, y0, x1, y1, [&](uint32_t page, uint32_t, uint32_t)
                  {
                      m_shadowSerial[page] = m_pageSerial[page];
                      m_shadowKey[page] = key;
                  });
}

// Turns a prepared primitive into the same one scaled, drawn into the
// shadow. A pixel is sampled at its centre, so pixel X of the larger
// picture is at (X + 0.5) / scale of the game's: every position is
// multiplied, and what changes per pixel divided.
void GSCpuBackend::ScaleUp(PreparedPrimitive &primitive, SurfaceScale scale) const
{
    const int nx = scale.x, ny = scale.y;
    const float sx = static_cast<float>(nx), sy = static_cast<float>(ny);
    FastPipeline &p = primitive.pipeline;
    p.target = m_shadow.get();
    p.targetMask = m_shadowMask;
    p.frame = ShadowLayout(p.frame, scale);
    p.depth = ShadowLayout(p.depth, scale);
    p.scissorX0 *= nx;
    p.scissorY0 *= ny;
    p.scissorX1 = p.scissorX1 * nx + nx - 1;
    p.scissorY1 = p.scissorY1 * ny + ny - 1;
    primitive.minX *= nx;
    primitive.minY *= ny;
    primitive.maxX = primitive.maxX * nx + nx - 1;
    primitive.maxY = primitive.maxY * ny + ny - 1;
    if (primitive.line)
    {
        primitive.lineX0 = primitive.lineX0 * nx + nx / 2;
        primitive.lineY0 = primitive.lineY0 * ny + ny / 2;
        primitive.lineX1 = primitive.lineX1 * nx + nx / 2;
        primitive.lineY1 = primitive.lineY1 * ny + ny / 2;
        return;
    }
    if (primitive.sprite)
    {
        // The frame being squeezed into a field: the game takes it from a
        // line further down every other field, which is what puts the two
        // fields on different lines of a television. The whole frame is
        // wanted in the same place every time.
        if (ny > nx && p.tme && std::fabs(primitive.tv1 - primitive.tv0) >= primitive.spanY * 1.5f)
        {
            const float first = std::min(primitive.tv0, primitive.tv1);
            const float odd = first - 2.0f * std::floor(first * 0.5f);
            primitive.tv0 -= odd;
            primitive.tv1 -= odd;
        }
        primitive.originX *= nx;
        primitive.originY *= ny;
        primitive.spanX *= sx;
        primitive.spanY *= sy;
        return;
    }
    // An edge, A * (X - x2) + B * (Y - y2) + C in sixteenths of the game's
    // pixels, times both scales: whole numbers still.
    primitive.fx2 *= sx;
    primitive.fy2 *= sy;
    primitive.x2Sixteenths *= nx;
    primitive.y2Sixteenths *= ny;
    for (int i = 0; i < 3; ++i)
    {
        primitive.wa[i] /= sx;
        primitive.wb[i] /= sy;
        primitive.invWa[i] *= sx;
        primitive.edgeA[i] *= ny;
        primitive.edgeB[i] *= nx;
        primitive.edgeC[i] *= nx * ny;
    }
    for (PreparedPrimitive::Plane *plane : {&primitive.red, &primitive.green, &primitive.blue, &primitive.alpha, &primitive.fog,
                                            &primitive.texS, &primitive.texT, &primitive.texQ})
    {
        plane->dx /= sx;
        plane->dy /= sy;
    }
    primitive.zDx /= nx;
    primitive.zDy /= ny;
}

// A scaled sprite that does nothing but copy a frame buffer on to another
// (filtered, perhaps mixed with what is there): the game squeezing its frame
// into a field, most of all, which is every pixel of the picture twice over
// each frame. It is drawn by BlitRows instead of the general path, and it
// takes the texture from the shadow when the frame buffer it is has a larger
// copy there, so that a higher resolution reaches the display. False when
// the primitive is anything else.
bool GSCpuBackend::PrepareBlit(PreparedPrimitive &scaled, const GSContext &context)
{
    const FastPipeline &p = scaled.pipeline;
    if (!scaled.sprite || !p.tme || !p.fst || p.decoded || p.regionRepeat || p.texKind != TextureKind::Direct32 || p.tfx != 1u ||
        p.fge || p.alphaTest || p.date || !p.zmask || p.ztst != 1u || p.frameKind != FrameKind::C32 || p.fbmsk != 0u ||
        (p.abe && p.pabe) || (context.tex0.tbp0 & 31u) != 0u || !p.texture.table || p.texture.spillsIntoNextPage)
        return false;
    // From the shadow only if these very pages are a surface drawn there,
    // laid out as the texture is. A texture that starts part of the way
    // into a frame buffer, or anything else that only looks like one, has
    // its copy somewhere else in the shadow or nowhere: filling one for it
    // here would write over another surface's.
    const SurfaceScale from = ScaleOf(context.tex0.tbp0 >> 5, context.tex0.tbw);
    if (from.larger() && m_shadow &&
        !ShadowStale(p.texture, from, p.sampledU0, std::max(p.sampledV0 - 2, 0), p.sampledU1, p.sampledV1))
    {
        scaled.blitSource = m_shadow.get();
        scaled.blitMask = m_shadowMask;
        scaled.blitLayout = ShadowLayout(p.texture, from);
        scaled.blitScaleX = from.x;
        scaled.blitScaleY = from.y;
    }
    else
    {
        scaled.blitSource = m_vram;
        scaled.blitMask = kVramMask;
        scaled.blitLayout = p.texture;
        scaled.blitScaleX = scaled.blitScaleY = 1;
    }
    // Down to the last row the sprite's coordinates name and no further:
    // filtering reaches half a texel past it, and below a frame buffer is
    // some other surface (the line of rubbish at the foot of the picture).
    const int rows = static_cast<int>(std::ceil(std::max(scaled.tv0, scaled.tv1)));
    scaled.blitMaxU = p.texW * scaled.blitScaleX - 1;
    scaled.blitMaxV = std::min(p.texH, std::max(rows, 1)) * scaled.blitScaleY - 1;
    scaled.blit = true;
    return true;
}

// Rows yFirst..yLast of such a copy: for each, the two rows of the source it
// lies between are fetched once, and every pixel is the four texels around
// it weighed by how near they are (as FastPipeline::sample does), then mixed
// with the pixel already there if the primitive blends.
void GSCpuBackend::BlitRows(const PreparedPrimitive &q, int yFirst, int yLast)
{
    const FastPipeline &p = q.pipeline;
    const int y0 = std::max(yFirst, q.minY), y1 = std::min(yLast, q.maxY);
    if (y0 > y1 || q.maxX < q.minX)
        return;
    // Texels of the source's copy per pixel drawn, and where the first pixel is.
    const double stepU = static_cast<double>(q.tu1 - q.tu0) / q.spanX * q.blitScaleX;
    const double stepV = static_cast<double>(q.tv1 - q.tv0) / q.spanY * q.blitScaleY;
    const double firstU = (q.tu0 * q.blitScaleX) + (static_cast<double>(q.minX - q.originX) + 0.5) * stepU - 0.5;
    const double lastU = firstU + static_cast<double>(q.maxX - q.minX) * stepU;
    const int lowU = static_cast<int>(std::floor(std::min(firstU, lastU)));
    const int count = static_cast<int>(std::floor(std::max(firstU, lastU))) - lowU + 2;
    thread_local std::vector<uint32_t> fetched;
    fetched.resize(static_cast<size_t>(count) * 2u);
    uint32_t *const upper = fetched.data(), *const lower = fetched.data() + count;
    const int64_t fixedStep = static_cast<int64_t>(std::llround(stepU * 65536.0));
    const int64_t fixedFirst = static_cast<int64_t>(std::llround((firstU - lowU) * 65536.0));
    const int alphaFix = p.fix;
    for (int y = y0; y <= y1; ++y)
    {
        const double sv = (q.tv0 * q.blitScaleY) + (static_cast<double>(y - q.originY) + 0.5) * stepV - 0.5;
        const int v = static_cast<int>(std::floor(sv));
        const uint32_t wy = static_cast<uint32_t>((sv - v) * 256.0 + 0.5);
        const FastPipeline::Row rowA = FastPipeline::rowOf(q.blitLayout, clampInt(v, 0, q.blitMaxV));
        const FastPipeline::Row rowB = FastPipeline::rowOf(q.blitLayout, clampInt(v + 1, 0, q.blitMaxV));
        for (int i = 0; i < count; ++i)
        {
            const int u = clampInt(lowU + i, 0, q.blitMaxU);
            std::memcpy(&upper[i], q.blitSource + ((FastPipeline::unitIn(q.blitLayout, rowA, u) * 4u) & (q.blitMask - 3u)), 4u);
            std::memcpy(&lower[i], q.blitSource + ((FastPipeline::unitIn(q.blitLayout, rowB, u) * 4u) & (q.blitMask - 3u)), 4u);
        }
        const FastPipeline::Row frameRow = FastPipeline::rowOf(p.frame, y);
        int64_t at = fixedFirst;
        for (int x = q.minX; x <= q.maxX; ++x, at += fixedStep)
        {
            const int i = clampInt(static_cast<int>(at >> 16), 0, count - 2);
            const uint32_t wx = static_cast<uint32_t>((at & 0xFFFF) + 128) >> 8;
            uint32_t colour = lerpColor(lerpColor(upper[i], upper[i + 1], wx), lerpColor(lower[i], lower[i + 1], wx), wy);
            const uint32_t unit = FastPipeline::unitIn(p.frame, frameRow, x);
            int a = p.tcc ? static_cast<int>(colour >> 24) : q.v[1].a;
            if (p.abe)
            {
                const uint32_t there = p.tread32(unit);
                const int alpha = p.csel == 0u ? a : (p.csel == 1u ? static_cast<int>(there >> 24) : alphaFix);
                auto blend = [&](int source, int dest)
                {
                    const int difference = ((source & p.maskAS) | (dest & p.maskAD)) - ((source & p.maskBS) | (dest & p.maskBD));
                    return static_cast<uint32_t>(clampU8(((difference * alpha) >> 7) + ((source & p.maskDS) | (dest & p.maskDD))));
                };
                colour = blend(static_cast<int>(colour & 0xFFu), static_cast<int>(there & 0xFFu)) |
                         (blend(static_cast<int>((colour >> 8) & 0xFFu), static_cast<int>((there >> 8) & 0xFFu)) << 8) |
                         (blend(static_cast<int>((colour >> 16) & 0xFFu), static_cast<int>((there >> 16) & 0xFFu)) << 16);
            }
            if (p.fba)
                a |= 0x80;
            p.twrite32(unit, (colour & 0x00FFFFFFu) | (static_cast<uint32_t>(a & 0xFF) << 24));
        }
    }
}

// The picture a display circuit shows, from the shadow: `width` by `height`
// of the game's pixels from (originX, originY) of the frame, scaled, as
// packed RGBA. False when the frame has no copy that size.
bool GSCpuBackend::CopyScaledFrame(const GSFrameReg &frame, SurfaceScale scale, uint32_t originX, uint32_t originY, uint32_t width,
                                   uint32_t height, std::vector<uint8_t> &outPixels)
{
    bool card;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        card = m_gpu != nullptr;
    }
    if (card)
        return GpuCopyFrame(frame, scale, originX, originY, width, height, outPixels);
    const uint32_t fbw = std::max<uint32_t>(frame.fbw, 1u);
    const GSMem::SurfaceLayout layout = GSMem::LayoutOf(frame.psm, framePageBaseToBlock(frame.fbp), fbw);
    if (!scale.larger() || !layout.table || layout.spillsIntoNextPage || width == 0u || height == 0u ||
        (layout.unitBits != 32u && layout.unitBits != 16u))
        return false;
    const int x0 = static_cast<int>(originX), y0 = static_cast<int>(originY);
    const int x1 = x0 + static_cast<int>(width) - 1, y1 = y0 + static_cast<int>(height) - 1;
    for (int attempt = 0;; ++attempt)
    {
        uint64_t waitFor = 0;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_shadow)
                return false;
            waitFor = LastBatchTouching(layout, x0, y0, x1, y1, false, "present");
            if (waitFor != 0u && attempt >= 3)
            {
                WaitForBatch(waitFor);
                waitFor = 0u;
            }
            if (waitFor == 0u)
            {
                if (ShadowStale(layout, scale, x0, y0, x1, y1))
                    FillShadow(layout, scale, x0, y0, x1, y1);
                const GSMem::SurfaceLayout scaled = ShadowLayout(layout, scale);
                const uint32_t outWidth = width * static_cast<uint32_t>(scale.x), outHeight = height * static_cast<uint32_t>(scale.y);
                outPixels.resize(static_cast<size_t>(outWidth) * outHeight * 4u);
                const bool wide = layout.unitBits == 32u;
                const uint8_t *shadow = m_shadow.get();
                for (uint32_t y = 0; y < outHeight; ++y)
                {
                    const FastPipeline::Row row = FastPipeline::rowOf(scaled, y0 * scale.y + static_cast<int>(y));
                    uint8_t *out = outPixels.data() + static_cast<size_t>(y) * outWidth * 4u;
                    for (uint32_t x = 0; x < outWidth; ++x, out += 4)
                    {
                        const uint32_t unit = FastPipeline::unitIn(scaled, row, x0 * scale.x + static_cast<int>(x));
                        uint32_t colour;
                        if (wide)
                        {
                            std::memcpy(&colour, shadow + ((unit * 4u) & (m_shadowMask - 3u)), sizeof(colour));
                        }
                        else
                        {
                            uint16_t narrow;
                            std::memcpy(&narrow, shadow + ((unit * 2u) & (m_shadowMask - 1u)), sizeof(narrow));
                            colour = rgba5551To8888(narrow);
                        }
                        out[0] = static_cast<uint8_t>(colour);
                        out[1] = static_cast<uint8_t>(colour >> 8);
                        out[2] = static_cast<uint8_t>(colour >> 16);
                        out[3] = 255u;
                    }
                }
                return true;
            }
        }
        WaitForBatch(waitFor);
    }
}

namespace
{
    std::atomic<float> g_flatNarrow{1.0f};
    std::atomic<uint32_t> g_flatChanges{0u};
    std::mutex g_flatMutex;
    ps2x::FlatLayer g_flatLayer;
    std::atomic<uint64_t> g_flatTick{0u};
    constexpr uint64_t kFlatSeenFor = 16u; // vertical blanks
    // (FlatLayer::screens) The draws of the scene in two vertical blanks
    // past which there is a scene (a clear of the frame is no scene).
    constexpr uint32_t kFlatScene = 16u;
}

void GSCpuBackend::NoteFlatFrame(uint64_t vsyncTick)
{
    g_flatTick.store(vsyncTick, std::memory_order_relaxed);
}

void ps2x::setFlatLayer(const FlatLayer &layer)
{
    std::lock_guard<std::mutex> lock(g_flatMutex);
    if (std::memcmp(&g_flatLayer, &layer, sizeof(layer)) == 0)
        return;
    g_flatLayer = layer;
    g_flatChanges.fetch_add(1u, std::memory_order_relaxed);
    g_flatNarrow.store(layer.narrow > 0.0f && layer.narrow < 1.0f ? layer.narrow : 1.0f, std::memory_order_relaxed);
}

bool GSCpuBackend::NarrowFlat(const GSPrimitiveBatch &batch)
{
    const float narrow = g_flatNarrow.load(std::memory_order_relaxed);
    if (narrow >= 1.0f)
        return false;
    // The GS thread's own copy of what was asked for.
    static ps2x::FlatLayer layer;
    static uint32_t changes = 0u;
    if (const uint32_t now = g_flatChanges.load(std::memory_order_relaxed); now != changes)
    {
        std::lock_guard<std::mutex> lock(g_flatMutex);
        layer = g_flatLayer;
        changes = now;
    }
    const GSDrawState &state = batch.state;
    const GSContext &ctx = state.context;
    const float width = layer.width;
    if (static_cast<float>(ctx.frame.fbw * 64u) != width)
        return false;
    // (layer.screens) Every two vertical blanks: the layers that covered
    // the whole frame over a scene in the two before.
    const bool screens = layer.screens != 0u;
    if (screens)
    {
        const uint64_t tick = g_flatTick.load(std::memory_order_relaxed);
        if (tick < m_flatCoverFrom || tick >= m_flatCoverFrom + 2u)
        {
            m_flatWholeCount = 0u;
            for (uint32_t i = 0; i < m_flatCoverCount && m_flatSceneDraws > kFlatScene; ++i)
            {
                if (m_flatCovers[i].whole && m_flatWholeCount < m_flatWhole.size())
                    m_flatWhole[m_flatWholeCount++] = m_flatCovers[i].depth;
            }
            m_flatCoverCount = 0u;
            m_flatSceneDraws = 0u;
            m_flatCoverFrom = tick;
        }
    }
    int count = 0;
    switch (state.prim.type)
    {
    case GS_PRIM_SPRITE:
    case GS_PRIM_LINE:
    case GS_PRIM_LINESTRIP:
        count = 2;
        break;
    case GS_PRIM_TRIANGLE:
    case GS_PRIM_TRISTRIP:
    case GS_PRIM_TRIFAN:
        count = 3;
        break;
    default:
        return false;
    }
    if (batch.vertexCount < count)
        return false;
    const bool sprite = state.prim.type == GS_PRIM_SPRITE;

    // One depth for all of it (a sprite has its second vertex's).
    const double z = batch.vertices[count - 1].z;
    if (!sprite)
    {
        for (int i = 0; i < count - 1; ++i)
        {
            if (batch.vertices[i].z != z)
            {
                ++m_flatSceneDraws; // the scene's own shapes
                return false;
            }
        }
    }
    const float offsetX = static_cast<float>(ctx.xyoffset.ofx) * 0.0625f, offsetY = static_cast<float>(ctx.xyoffset.ofy) * 0.0625f;
    float left = batch.vertices[0].x - offsetX, right = left;
    float top = batch.vertices[0].y - offsetY, bottom = top;
    for (int i = 1; i < count; ++i)
    {
        left = std::min(left, batch.vertices[i].x - offsetX);
        right = std::max(right, batch.vertices[i].x - offsetX);
        top = std::min(top, batch.vertices[i].y - offsetY);
        bottom = std::max(bottom, batch.vertices[i].y - offsetY);
    }

    const double depth = layer.depth;
    const bool depthTested = ((ctx.test >> 16) & 1u) != 0u && ((ctx.test >> 17) & 3u) >= 2u;
    float about;
    bool farSideStays = false;
    if (z == depth || z >= layer.ceiling)
    {
        if (screens && right > 0.0f && left < width)
        {
            // What this layer has covered in these vertical blanks.
            FlatCover *cover = nullptr;
            for (uint32_t i = 0; i < m_flatCoverCount && cover == nullptr; ++i)
            {
                if (m_flatCovers[i].depth == z)
                    cover = &m_flatCovers[i];
            }
            if (cover == nullptr && m_flatCoverCount < m_flatCovers.size())
            {
                cover = &m_flatCovers[m_flatCoverCount++];
                *cover = {z, left, top, right, bottom, false};
            }
            if (cover != nullptr)
            {
                cover->x0 = std::min(cover->x0, left);
                cover->y0 = std::min(cover->y0, top);
                cover->x1 = std::max(cover->x1, right);
                cover->y1 = std::max(cover->y1, bottom);
                cover->whole = cover->x0 <= static_cast<float>(ctx.scissor.x0) + 0.5f &&
                               cover->x1 >= static_cast<float>(ctx.scissor.x1) + 0.5f &&
                               cover->y0 <= static_cast<float>(ctx.scissor.y0) + 0.5f &&
                               cover->y1 >= static_cast<float>(ctx.scissor.y1) + 0.5f;
                if (cover->whole && m_flatSceneDraws > kFlatScene)
                    return false;
            }
            for (uint32_t i = 0; i < m_flatWholeCount; ++i)
            {
                if (m_flatWhole[i] == z)
                    return false;
            }
        }
        // Nothing of it on the frame, or all the way across it (unless a
        // picture that is, with wholeWidth), or a picture of the scene.
        const bool across = left <= 0.5f && right >= width - 0.5f;
        if (right <= 0.0f || left >= width || (across && (layer.wholeWidth == 0u || !state.prim.tme)))
            return false;
        if (state.prim.tme && (ctx.tex0.psm == 0u || ctx.tex0.psm == 1u))
            return false;
        // Where a side keeps what it takes: its edge of the frame, or the middle.
        auto towardsOf = [&](const ps2x::FlatLayer::Side &side)
        {
            return side.towards < 0 ? 0.0f : side.towards == 2 ? width * 0.5f : width;
        };
        // (Side::takes) The first side that decides by the middle of a
        // first piece, for clusters (bit 1) or text (bit 2), and has this
        // piece's middle: where it keeps it; null for none.
        float sideAbout = 0.0f;
        auto sideTaking = [&](int bit) -> const float *
        {
            const float x = (left + right) * 0.5f, y = (top + bottom) * 0.5f;
            for (const ps2x::FlatLayer::Side &side : layer.sides)
            {
                if (side.towards != 0 && (side.takes & bit) != 0 && x >= side.x0 && x <= side.x1 && y >= side.y0 &&
                    y <= side.y1)
                {
                    sideAbout = towardsOf(side);
                    return &sideAbout;
                }
            }
            return nullptr;
        };
        auto touches = [&](const FlatCluster &cluster, float reach)
        {
            return cluster.set && left <= cluster.x1 + reach && right >= cluster.x0 - reach && top <= cluster.y1 + reach &&
                   bottom >= cluster.y0 - reach;
        };
        auto grow = [&](FlatCluster &cluster)
        {
            cluster.x0 = std::min(cluster.x0, left);
            cluster.y0 = std::min(cluster.y0, top);
            cluster.x1 = std::max(cluster.x1, right);
            cluster.y1 = std::max(cluster.y1, bottom);
        };
        // (layer.pictures) What there has been of late, newest first.
        const bool pictures = layer.pictures != 0u;
        const uint64_t tick = g_flatTick.load(std::memory_order_relaxed);
        const float tall = bottom - top;
        auto note = [&](std::array<FlatSeen, 16> &seen, uint32_t &at, const FlatCluster &box, float line)
        {
            seen[at++ % seen.size()] = {box, line, tick};
        };
        auto find = [&](const std::array<FlatSeen, 16> &seen, uint32_t at, auto &&fits) -> const FlatSeen *
        {
            for (uint32_t i = 1u; i <= seen.size(); ++i)
            {
                const FlatSeen &one = seen[(at - i) % seen.size()];
                if (one.box.set && tick - one.tick <= kFlatSeenFor && fits(one))
                    return &one;
            }
            return nullptr;
        };
        if (state.prim.tme && layer.text != 0u && ctx.tex0.tbp0 == layer.text && (sprite || layer.textSprites == 0u))
        {
            // A letter: of the text it is near, which is where its first
            // letter said.
            if (touches(m_flatText, 40.0f))
            {
                grow(m_flatText);
            }
            else
            {
                if (pictures && m_flatText.set)
                    note(m_flatTexts, m_flatTextsAt, m_flatText, m_flatLine);
                float textAbout = width * 0.5f;
                if (const float *side = sideTaking(2))
                {
                    textAbout = *side;
                }
                else if (touches(m_flatCluster, 24.0f))
                {
                    textAbout = m_flatCluster.about;
                }
                else if (pictures)
                {
                    // A picture on this line that other clusters have been drawn since.
                    const FlatSeen *picture = find(m_flatClusters, m_flatClustersAt, [&](const FlatSeen &one)
                    {
                        return touches(one.box, 24.0f) && one.box.y1 - one.box.y0 <= tall * 1.6f &&
                               std::min(bottom, one.box.y1) - std::max(top, one.box.y0) >= tall * 0.5f;
                    });
                    if (picture)
                        textAbout = picture->box.about;
                }
                m_flatText = {true, left, top, right, bottom, textAbout};
                m_flatLine = tall;
            }
            about = m_flatText.about;
        }
        else
        {
            if (pictures && m_flatText.set)
                note(m_flatTexts, m_flatTextsAt, m_flatText, m_flatLine);
            m_flatText.set = false;
            if (touches(m_flatCluster, 8.0f))
            {
                grow(m_flatCluster);
            }
            else
            {
                if (pictures && m_flatCluster.set)
                    note(m_flatClusters, m_flatClustersAt, m_flatCluster, 0.0f);
                m_flatCluster = {true, left, top, right, bottom, layer.middle != 0u ? width * 0.5f : (left + right) * 0.5f};
                // A picture set in a line of text is of that text, which is
                // drawn after it: where the text was the frame before.
                const float *area = sideTaking(1);
                const FlatSeen *text = area || !pictures ? nullptr : find(m_flatTexts, m_flatTextsAt, [&](const FlatSeen &one)
                {
                    return tall <= one.line * 1.6f && left >= one.box.x0 - 6.0f && right <= one.box.x1 + 6.0f &&
                           std::min(bottom, one.box.y1) - std::max(top, one.box.y0) >= tall * 0.5f;
                });
                if (area)
                {
                    m_flatCluster.about = *area;
                }
                else if (text)
                {
                    m_flatCluster.about = text->box.about;
                }
                else
                {
                    for (const ps2x::FlatLayer::Side &side : layer.sides)
                    {
                        if (side.towards != 0 && side.takes == 0 && left >= side.x0 && right <= side.x1 && top >= side.y0 &&
                            bottom <= side.y1)
                        {
                            m_flatCluster.about = towardsOf(side);
                            break;
                        }
                    }
                }
            }
            about = m_flatCluster.about;
            farSideStays = about == 0.0f || about == width;
        }
    }
    else if (z > depth || (layer.marks != 0u && sprite && depthTested && z > 0.0))
    {
        // Over something in the scene: the run of primitives at this depth
        // keeps the place its first one has.
        const float middle = (left + right) * 0.5f;
        if (!m_flatRun.set || m_flatRun.depth != z || std::fabs(middle - m_flatRun.about) > width * 0.15f)
        {
            m_flatRun.set = true;
            m_flatRun.depth = z;
            m_flatRun.about = middle;
        }
        about = m_flatRun.about;
    }
    else
    {
        ++m_flatSceneDraws;
        return false;
    }

    GSPrimitiveBatch &narrowed = m_flatBatch;
    narrowed = batch;
    for (int i = 0; i < count; ++i)
    {
        const float x = batch.vertices[i].x - offsetX;
        // (What reaches from a corner to the far side of the frame still does.)
        if (farSideStays && (about == 0.0f ? x >= width - 0.5f : x <= 0.5f))
            continue;
        narrowed.vertices[i].x = offsetX + about + (x - about) * narrow;
    }
    return true;
}

bool GSCpuBackend::DrawFast(const GSPrimitiveBatch &batch, FastKind kind)
{
    if (!m_rasterQueue)
        m_rasterQueue.reset(new RasterQueue());
    RasterQueue &queue = *m_rasterQueue;

    PreparedPrimitive primitive;
    const bool prepared = kind == FastKind::Sprite ? PrepareSprite(batch, primitive)
                          : kind == FastKind::Line ? PrepareLine(batch, primitive)
                                                   : PrepareTriangle(batch, primitive);
    if (!prepared)
        return false;
    if (primitive.empty())
        return true;
    FastPipeline &p = primitive.pipeline;

    // A channel shuffle is drawn by the card as what it is.
    if (kind == FastKind::Sprite && p.frameKind == FrameKind::C16 && m_shuffle == 0u && GpuShuffle(batch, primitive))
        return true;

    // Primitives wait together only while they draw to the same buffers.
    const GSContext &ctx = batch.state.context;
    if (!queue.pending.empty() &&
        (queue.fbp != ctx.frame.fbp || queue.fbw != ctx.frame.fbw || queue.fpsm != ctx.frame.psm ||
         queue.zbp != ctx.zbuf.zbp || queue.zpsm != ctx.zbuf.psm))
    {
        queue.submit("target");
    }

    // Its texture has to be read after everything that draws into it.
    if (p.tme)
        SubmitPrimitivesWriting(p.texture, p.sampledU0, p.sampledV0, p.sampledU1, p.sampledV1, "texture");

    p.useDecodedTexture(primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);

    // Drawn into the shadow as well? Then the shadow's pixels under it have
    // to be what VRAM's are before either is drawn.
    if (m_scale == 0)
        m_scale = ps2xGsDrawsInBackground(m_vram) ? ScaleSetting() : 1;
    const SurfaceScale scale = ScaleOf(batch.state.context.frame.fbp, batch.state.context.frame.fbw);
    // By the graphics card when it keeps the copy (of anything it can: a
    // 16-bit frame stays VRAM's alone), at any size.
    const bool card = GpuReady() && p.frameKind != FrameKind::C16;
    const bool twice = (card || (!m_gpu && scale.larger())) && !p.frame.spillsIntoNextPage && !p.depth.spillsIntoNextPage;
    const bool depthUsed = !p.zmask || p.ztst >= 2u;
    const uint64_t cardFrame = card ? GpuKey(p.frame, scale, -1) : 0u;
    const uint64_t cardDepth = card ? GpuKey(p.depth, scale, static_cast<int>(p.depthKind)) : 0u;
    if (twice && card)
    {
        // A sprite that writes every pixel it covers, whatever is there:
        // a clear, a copy. What its pages hold is of no interest then.
        const bool everyPixel = primitive.sprite && p.ztst == 1u && !p.date &&
                                (!p.alphaTest || p.atst == 1u || (p.atst == 0u && p.afail == 1u && p.zmask));
        const bool overFrame = everyPixel && p.fbmsk == 0u && p.frameKind == FrameKind::C32 && m_shuffle == 0u &&
                               (!p.abe || (!p.pabe && p.asel != 1u && p.bsel != 1u && p.dsel != 1u && p.csel != 1u));
        const bool overDepth = everyPixel && !p.zmask && (!p.alphaTest || p.atst == 1u);
        auto fill = [&](const GSMem::SurfaceLayout &layout, uint64_t key, int depthKind, bool overwritten)
        {
            if (!PagesStale(layout, key, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY))
                return;
            // Pages another of the card's surfaces has, and VRAM has not.
            GpuAdopt(layout, key, depthKind, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, overwritten);
            if (!PagesStale(layout, key, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY))
                return;
            if (overwritten)
            {
                // Only the pages it covers part of need VRAM's pixels.
                GpuFill(layout, scale, depthKind, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, true);
                if (!PagesStale(layout, key, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY))
                    return;
            }
            FlushPrimitivesTouching(layout, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, false, "shadow");
            GpuFill(layout, scale, depthKind, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, false);
        };
        fill(p.frame, cardFrame, -1, overFrame);
        if (depthUsed)
            fill(p.depth, cardDepth, static_cast<int>(p.depthKind), overDepth);
    }
    else if (m_gpu)
    {
        // Drawn into VRAM alone: VRAM has to have what the card drew there,
        // and in the texture.
        GpuDownload(p.frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, 2);
        if (depthUsed)
            GpuDownload(p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, 2);
        if (p.tme && !p.decoded)
            GpuDownload(p.texture, p.sampledU0, p.sampledV0, p.sampledU1, p.sampledV1, 2);
    }
    else if (twice)
    {
        if (!m_shadow)
        {
            // Room for the largest copy of every page of VRAM, in a size that wraps with a mask.
            size_t bytes = static_cast<size_t>(GSMem::MEMORY_SIZE);
            while (bytes < static_cast<size_t>(GSMem::MEMORY_SIZE) * 2u * static_cast<size_t>(m_scale * m_scale))
                bytes *= 2u;
            m_shadow.reset(new uint8_t[bytes]());
            m_shadowMask = static_cast<uint32_t>(bytes - 1u);
        }
        // The depth buffer only if the primitive tests against it or
        // writes it: one that does neither names whatever was left in ZBUF,
        // often pages that are something else altogether.
        const bool frameStale = ShadowStale(p.frame, scale, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        const bool depthStale = (!p.zmask || p.ztst >= 2u) &&
                                ShadowStale(p.depth, scale, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        if (frameStale)
        {
            FlushPrimitivesTouching(p.frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, false, "shadow");
            FillShadow(p.frame, scale, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        }
        if (depthStale)
        {
            FlushPrimitivesTouching(p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, false, "shadow");
            FillShadow(p.depth, scale, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        }
    }
    // The card alone: VRAM is not drawn into, and is behind from here on.
    const bool cardOnly = twice && card && m_cardOnly;
    MarkWritten(p.frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, !cardOnly);
    if (!p.zmask)
        MarkWritten(p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY, !cardOnly);
    if (twice && card)
    {
        MarkPages(p.frame, cardFrame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        if (!p.zmask)
            MarkPages(p.depth, cardDepth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        if (cardOnly)
        {
            SetCardAhead(p.frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
            if (!p.zmask)
                SetCardAhead(p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        }
    }
    else if (twice)
    {
        MarkShadowDrawn(p.frame, scale, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
        if (!p.zmask)
            MarkShadowDrawn(p.depth, scale, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
    }

    // A texture sampled from VRAM while drawing can wait with the others
    // unless it is its own target (every pixel written changes what the next
    // one reads). That one is drawn in one piece, rows in order, after all
    // that came before it and before anything that comes after: by the pool,
    // as a batch of its own that is one band, when VRAM alone is drawn into
    // and its texels need no palette (which is looked up on this thread). A
    // sprite that blurs the whole frame into itself is some milliseconds, and
    // drawn here it was those and as many again of waiting for the pool to
    // get to it, with nothing decoded meanwhile. Otherwise now, on this
    // thread. Still a batch of its own with the same pages, it is shared out
    // among the pool's threads where its rows or its columns do not read
    // each other (RasterQueue::sharingOf): the two sprites of a blur that
    // smears right and then down.
    const bool live = p.tme && !p.decoded;
    if (live && p.textureIsTarget)
    {
        if (!twice && p.texKind < TextureKind::Index8)
        {
            queue.submit("direct");
            queue.fbp = ctx.frame.fbp;
            queue.fbw = ctx.frame.fbw;
            queue.fpsm = ctx.frame.psm;
            queue.zbp = ctx.zbuf.zbp;
            queue.zpsm = ctx.zbuf.psm;
            addPages(queue.written, p.frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
            if (!p.zmask)
                addPages(queue.written, p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
            addPages(queue.read, p.texture, p.sampledU0, p.sampledV0, p.sampledU1, p.sampledV1);
            queue.pendingPixels += static_cast<uint64_t>(primitive.maxX - primitive.minX + 1) *
                                   static_cast<uint64_t>(primitive.maxY - primitive.minY + 1);
            // The queued copy must not point at this call's draw state.
            p.drawState = nullptr;
            const RasterQueue::Sharing sharing = RasterQueue::sharingOf(primitive);
            if (sharing == RasterQueue::Sharing::Strips)
            {
                const int width = RasterQueue::kStripWidth;
                for (int first = primitive.minX - primitive.minX % width; first <= primitive.maxX; first += width)
                {
                    queue.pending.push_back(primitive);
                    PreparedPrimitive &strip = queue.pending.back();
                    strip.minX = std::max(primitive.minX, first);
                    strip.maxX = std::min(primitive.maxX, first + width - 1);
                }
            }
            else
            {
                if (sharing == RasterQueue::Sharing::Whole)
                {
                    queue.stats.wholeFbp = ctx.frame.fbp;
                    queue.stats.wholeZbp = ctx.zbuf.zbp;
                    queue.stats.wholeZpsm = static_cast<uint8_t>(ctx.zbuf.psm);
                    queue.stats.wholeZtst = static_cast<uint8_t>(p.ztst);
                }
                queue.pending.push_back(primitive);
            }
            queue.submit("direct", sharing);
            return true;
        }
        queue.run("direct");
        if (twice && card)
            GpuDraw(batch, primitive, scale);
        if (cardOnly)
            return true;
        Rasterise(primitive, primitive.minY, primitive.maxY);
        if (twice && !card)
        {
            ScaleUp(primitive, scale);
            PrepareBlit(primitive, ctx);
            Rasterise(primitive, primitive.minY, primitive.maxY);
        }
        return true;
    }

    if (cardOnly)
    {
        GpuDraw(batch, primitive, scale);
        return true;
    }

    // What this primitive writes must not be something a queued one still has
    // to sample.
    PageSet writes{};
    addPages(writes, p.frame, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
    if (!p.zmask)
        addPages(writes, p.depth, primitive.minX, primitive.minY, primitive.maxX, primitive.maxY);
    if (!queue.pending.empty() && intersects(writes, queue.read))
        queue.submit("texture");

    if (queue.pending.empty())
    {
        queue.fbp = ctx.frame.fbp;
        queue.fbw = ctx.frame.fbw;
        queue.fpsm = ctx.frame.psm;
        queue.zbp = ctx.zbuf.zbp;
        queue.zpsm = ctx.zbuf.psm;
    }
    for (size_t i = 0; i < writes.size(); ++i)
        queue.written[i] |= writes[i];
    // A decoded copy is no reason for a transfer to its pages to wait.
    if (live)
        addPages(queue.read, p.texture, p.sampledU0, p.sampledV0, p.sampledU1, p.sampledV1);
    queue.pendingPixels += static_cast<uint64_t>(primitive.maxX - primitive.minX + 1) *
                           static_cast<uint64_t>(primitive.maxY - primitive.minY + 1);
    if (twice && card)
        GpuDraw(batch, primitive, scale);
    // The queued copy must not point at this call's draw state.
    p.drawState = nullptr;
    queue.pending.push_back(primitive);
    if (twice && !card)
    {
        ScaleUp(primitive, scale);
        PrepareBlit(primitive, ctx);
        queue.pendingPixels += static_cast<uint64_t>(primitive.maxX - primitive.minX + 1) *
                               static_cast<uint64_t>(primitive.maxY - primitive.minY + 1);
        queue.pending.push_back(primitive);
    }

    // Enough for the pool to start on if it has nothing to do; otherwise let
    // the batch grow.
    if (queue.pending.size() >= RasterQueue::kMaxPending)
        queue.submit("full");
    else if (queue.pendingPixels >= RasterQueue::kEagerPixels && !queue.busy())
        queue.submit("idle");
    return true;
}

#include "gs_cpu_raster_gpu.inl"
