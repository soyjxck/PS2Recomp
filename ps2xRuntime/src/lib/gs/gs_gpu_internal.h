#pragma once

// Between the renderer (gs_gpu_renderer.cpp), which decides what is drawn
// and how, and what carries that out in one graphics API (gs_gpu_gl.cpp,
// gs_gpu_d3d12.cpp, gs_gpu_vulkan.cpp). Nothing here is the GS's: by the
// time an Executor is called, a primitive is a list of draws with their
// blend state, masks and shader numbers, and a rectangle is a rectangle of
// a surface's own pixels.

#include "runtime/gs/gs_gpu_renderer.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace GSGpu
{
    // The side of the textures pixels from elsewhere go through (Fill), and
    // that read-backs at the game's size come from.
    constexpr int kScratchSize = 1024;

    struct SurfaceInfo
    {
        SurfaceKind kind = SurfaceKind::Colour;
        int width = 0, height = 0; // the game's pixels
        int scaleX = 1, scaleY = 1;

        int pixelsWide() const { return width * scaleX > 1 ? width * scaleX : 1; }
        int pixelsHigh() const { return height * scaleY > 1 ? height * scaleY : 1; }
    };

    enum class BlendOp : uint8_t
    {
        Add,             // source + destination
        Subtract,        // source - destination
        ReverseSubtract, // destination - source
    };

    enum class BlendFactor : uint8_t
    {
        Zero,
        One,
        Source1Colour, // the shader's second output
        DestColour,
        DestAlpha,
    };

    // Colour and alpha have their own factors; alpha is always added.
    struct BlendState
    {
        uint8_t enable = 0;
        BlendOp colourOp = BlendOp::Add;
        BlendFactor sourceColour = BlendFactor::One, destColour = BlendFactor::Zero;
        BlendFactor sourceAlpha = BlendFactor::One, destAlpha = BlendFactor::Zero;
    };

    enum class DepthTest : uint8_t
    {
        Off, // no depth buffer in the draw
        Always,
        GreaterEqual,
        Greater,
    };

    enum : uint8_t
    {
        WriteRed = 1,
        WriteGreen = 2,
        WriteBlue = 4,
        WriteAlpha = 8,
    };

    // The draw shader's uniforms (gs_gpu_shaders.cpp), in the order and at
    // the offsets a std140 block of them has: OpenGL sets them one by one,
    // the others are handed these bytes.
    struct DrawUniforms
    {
        float toClip[4]{};
        float fogColour[3]{};
        float ta0 = 0.0f;
        int32_t region[4]{}; // MINU, MAXU, MINV, MAXV
        int32_t wrap[2]{};
        int32_t texSize[2]{};
        int32_t texOrigin[2]{};
        int32_t texExtent[2]{};
        float surfaceTexel[2]{};
        float blendSource[2]{};
        float blendDest[2]{};
        float aref = 0.0f;
        float fix = 0.0f;
        int32_t textureMode = 0, linear = 0, tfx = 0, tcc = 0;
        int32_t texAlphaFixed = 0, shuffle = 0, aem = 0, fog = 0;
        int32_t alphaTest = 0, atst = 0, output = 0, blendAlpha = 0;
        int32_t pabe = 0, fba = 0, alphaSplit = 0, date = 0;
        int32_t frameBlend = 0;
        int32_t unused[3]{};
    };
    static_assert(sizeof(DrawUniforms) == 192, "the std140 block of gs_gpu_shaders.cpp");
    static_assert(offsetof(DrawUniforms, region) == 32 && offsetof(DrawUniforms, surfaceTexel) == 80 &&
                      offsetof(DrawUniforms, textureMode) == 112 && offsetof(DrawUniforms, frameBlend) == 176,
                  "the std140 block of gs_gpu_shaders.cpp");

    // The fill shader's: a rectangle of the target (clip coordinates of its
    // first and last corner), drawn from texels of a source.
    struct FillUniforms
    {
        float rect[4]{};
        float size[2]{};    // how many texels the rectangle is across and down
        float step[2]{};    // source texels to a pixel
        float origin[2]{};  // the source texel of the rectangle's first corner
        float texel[2]{};   // one over the source's size (mode 2)
        int32_t mode = 0;   // 0 the texel as it is, 1 its red as depth, 2 the source filtered
        int32_t unused[3]{};
    };
    static_assert(sizeof(FillUniforms) == 64, "the std140 block of gs_gpu_shaders.cpp");

    // One draw call of a primitive's vertices.
    struct DrawPass
    {
        BlendState blend;
        uint8_t writeMask = 0; // WriteRed...
        uint8_t writeDepth = 0;
        int32_t alphaTest = 0; // 0 none, 1 keep what passes, 2 keep what fails
        int32_t output = 0;    // 0 the colour, 1 white
        int32_t alphaSplit = 0;
        float blendSource[2]{1.0f, 0.0f};
        float blendDest[2]{0.0f, 0.0f};
    };

    // Vertices of a batch drawn into a surface, in up to four passes.
    struct DrawCall
    {
        uint32_t colour = 0;
        uint32_t depth = 0;   // 0: depth is neither tested nor written
        SurfaceInfo target;   // of `colour`
        int scissor[4]{};     // x, y, width, height, in the surface's pixels
        bool frameBlend = false; // the shader built with PS2X_FRAME_BLEND
        DepthTest depthTest = DepthTest::Off;

        bool textured = false;
        uint32_t texture = 0;       // the surface read, unless
        bool ownTexture = false;    // the frame copy is (the surface drawn into, as it was)
        bool linear = false;
        bool frame = false;         // the frame copy is read at the pixel drawn (uDate, uFrameBlend)

        DrawUniforms uniforms; // all but what a pass sets
        size_t first = 0, count = 0;

        DrawPass passes[4];
        int passCount = 0;
    };

    // Everything on the renderer's own thread, which is the only one to
    // touch an Executor.
    class Executor
    {
    public:
        virtual ~Executor() = default;

        // False: nothing can be drawn (the renderer then answers every
        // read with nothing).
        virtual bool Start() = 0;
        virtual void Stop() {}

        // The vertices the batch's draws index, and the end of the batch
        // (what was asked is on its way to the card).
        virtual void BeginBatch(const Vertex *vertices, size_t count) = 0;
        virtual void EndBatch() = 0;

        // A Colour or Depth surface starts all zero.
        virtual void CreateSurface(uint32_t id, const SurfaceInfo &info) = 0;
        // What both sizes have is kept, the rest is zero.
        virtual void ResizeSurface(uint32_t id, const SurfaceInfo &from, const SurfaceInfo &to) = 0;
        virtual void ReleaseSurface(uint32_t id) = 0;
        // All of a Texture's texels; `sameSize` when it had that size already.
        virtual void SetTexture(uint32_t id, int width, int height, bool sameSize, const uint8_t *rgba) = 0;
        // The game's pixels (RGBA bytes, or floats of depth) into a
        // rectangle of a surface, each as many pixels as its scale says.
        // `width` is at most kScratchSize.
        virtual void Fill(uint32_t id, const SurfaceInfo &info, bool depth, int x, int y, int width, int height, const uint8_t *pixels) = 0;

        // The frame copy: a texture at least `copyWidth` by `copyHeight`,
        // into which the rectangle of the surface's pixels (it may be
        // empty) is copied at the same place.
        virtual void CopyFrame(uint32_t colour, int copyWidth, int copyHeight, int left, int top, int right, int bottom) = 0;
        virtual void Draw(const DrawCall &call) = 0;

        // A rectangle of a Colour surface's own pixels, into rows
        // `rowPixels` long.
        virtual void ReadColour(uint32_t id, int x, int y, int width, int height, uint8_t *out, int rowPixels) = 0;
        // A rectangle of the game's pixels of a surface larger than the
        // game's: colour filtered down, depth from the middle of each.
        virtual void ReadBackColour(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, uint8_t *out) = 0;
        virtual void ReadBackDepth(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, float *out) = 0;

        // A picture `width` by `height` for the window: black, with the
        // `across` by `down` pixels of the surface at (x, y) in its first
        // corner (none when either is not positive). To be published with
        // PublishShown once it is on its way.
        virtual void Show(uint32_t id, int x, int y, int across, int down, uint32_t width, uint32_t height) = 0;
    };

    // What LatestShown gives from now on. `texture` is the executor's own
    // name for the picture (an OpenGL texture, or a number that only says
    // which of its pictures it is).
    void PublishShown(uint32_t texture, uint32_t width, uint32_t height);

    namespace gl
    {
        bool PrepareContext();
        bool ContextReady();
        // The window's thread, before it draws the latest picture.
        void WaitForShown();
        std::unique_ptr<Executor> MakeExecutor();
    }

    // Their device is the window's (ps2_video.h): ready once that has
    // started.
    namespace d3d12
    {
        bool Ready();
        std::unique_ptr<Executor> MakeExecutor();
    }

    namespace vulkan
    {
        bool Ready();
        std::unique_ptr<Executor> MakeExecutor();
    }
}
