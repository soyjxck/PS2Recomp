// The GS's buffers drawn by the graphics card: see gs_gpu_renderer.h.
//
// Calls on a Renderer only fill a list of commands (and one array of
// vertices for all the draws in it), which Flush hands to the renderer's
// own thread. That thread decides here how each command is drawn, and has
// it carried out by an Executor in the graphics API in force
// (gs_gpu_internal.h; gs_gpu_gl.cpp is OpenGL's).
//
// How a GS primitive becomes a draw call:
//
// - Positions are the game's pixels; the viewport is the whole surface, so
//   a larger surface is the same picture with more pixels in it. Texture
//   coordinates arrive multiplied by Q and are divided per pixel, as the
//   GS does (it has no perspective for anything else).
// - The fragment shader works in the GS's own 0..255 numbers and rounds
//   where it does (see gs_cpu_raster.cpp, FastPipeline::combine and
//   write), so that a surface no larger than the game's comes out all but
//   the same as the software one.
// - Blending: the GS computes (A - B) * alpha + D with A, B and D each the
//   pixel, what is there or nothing. That is always (pixel * X) + (there *
//   Y) with X and Y one of 0, 1, alpha, 1 - alpha, 1 + alpha or -alpha. The
//   shader multiplies by X and passes Y as a second output for the blend
//   state to multiply by (dual source blending); a negative one turns
//   the blend equation into a subtraction. Alpha from the frame buffer
//   and Y = 1 + alpha have no such form and are drawn in two passes. So
//   is Y = 1 - alpha where alpha may pass one (0x80; smoke does): the
//   pixels under it as a sum, the pixels over it as a difference.
// - An alpha test that keeps part of a failing pixel (its colour but not
//   its depth, say) is two passes as well: the pixels that pass, then the
//   ones that fail with less written.
// - The destination alpha test (draw only where the frame's alpha has, or
//   has not, its top bit: a mask a game draws first) needs the frame's
//   alpha in the shader, which may not read what it is drawing into: the
//   pixels the primitive can touch are copied to a texture of their own
//   first, and each such primitive is drawn by itself.

#include "runtime/gs/gs_gpu_renderer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <deque>
#include <mutex>
#include <thread>
#include <type_traits>
#include <unordered_map>

static_assert(sizeof(GSGpu::Vertex) == 32, "the vertex layout the executors give the card");
static_assert(std::has_unique_object_representations_v<GSGpu::Pipeline>, "pipelines are compared as bytes");

// Nothing but refusals where there is no graphics card to draw with, and in
// builds without a window (PS2X_GS_NO_GPU).
#if defined(PLATFORM_VITA) || defined(__ANDROID__) || defined(PS2X_GS_NO_GPU)

namespace GSGpu
{
    struct Reading::State
    {
    };
    struct Renderer::Impl
    {
    };
    bool PrepareContext() { return false; }
    bool ContextReady() { return false; }
    bool Reading::Wait(std::vector<uint8_t> &, uint32_t &, uint32_t &) { return false; }
    std::unique_ptr<Renderer> Renderer::Create() { return nullptr; }
    Renderer::Renderer() = default;
    Renderer::~Renderer() = default;
    uint32_t Renderer::NewSurface(SurfaceKind, int, int, int, int) { return 0; }
    void Renderer::Resize(uint32_t, int, int) {}
    void Renderer::Release(uint32_t) {}
    void Renderer::SetTexture(uint32_t, int, int, const uint32_t *) {}
    void Renderer::FillColour(uint32_t, int, int, int, int, const uint32_t *) {}
    void Renderer::FillDepth(uint32_t, int, int, int, int, const float *) {}
    void Renderer::Draw(const Pipeline &, const Vertex *, size_t) {}
    void Renderer::Flush() {}
    Reading Renderer::Read(uint32_t, int, int, int, int) { return {}; }
    Reading Renderer::ReadBack(uint32_t, int, int, int, int) { return {}; }
    Reading Renderer::Show(uint32_t, int, int, int, int) { return {}; }
    bool LatestShown(Shown &) { return false; }
}

#else

#include "gs_gpu_internal.h"
#include "runtime/ps2_video.h"

namespace GSGpu
{
    namespace
    {
        // What LatestShown gives: the renderer's thread writes one of two
        // pictures while the window may still be drawing the other.
        std::mutex g_shownMutex;
        Shown g_shown;

        struct Command
        {
            enum Type : uint8_t
            {
                NewSurface,
                Resize,
                Release,
                SetTexture,
                FillColour,
                FillDepth,
                Draw,
                Read,
                ReadBack,
                Show,
            };
            Type type = Draw;
            SurfaceKind kind = SurfaceKind::Colour;
            uint32_t surface = 0;
            int x = 0, y = 0, width = 0, height = 0;
            int scaleX = 1, scaleY = 1;
            size_t first = 0; // of its vertices, or of its bytes in the blob
            size_t count = 0;
            uint32_t pipeline = 0;
            // A draw that samples the surface it draws into: the texels it can reach.
            float sampled[4] = {1.0e9f, 1.0e9f, -1.0e9f, -1.0e9f};
            std::shared_ptr<Reading::State> reading;
        };

        struct Batch
        {
            std::vector<Command> commands;
            std::vector<Vertex> vertices;
            std::vector<Pipeline> pipelines;
            std::vector<uint8_t> blob;

            bool empty() const { return commands.empty(); }
            void clear()
            {
                commands.clear();
                vertices.clear();
                pipelines.clear();
                blob.clear();
            }
        };
    }

    struct Reading::State
    {
        std::mutex mutex;
        std::condition_variable ready;
        bool done = false;
        bool good = false;
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> pixels;
    };

    bool Reading::Wait(std::vector<uint8_t> &pixels, uint32_t &width, uint32_t &height)
    {
        if (!m_state)
            return false;
        std::unique_lock<std::mutex> lock(m_state->mutex);
        m_state->ready.wait(lock, [this]
                            { return m_state->done; });
        if (!m_state->good)
            return false;
        pixels.swap(m_state->pixels);
        width = m_state->width;
        height = m_state->height;
        return true;
    }

    // The API that shows the game draws the GS as well.
    bool PrepareContext()
    {
        switch (ps2x::video::api())
        {
        case ps2x::video::Api::Direct3D12:
            return d3d12::Ready();
        case ps2x::video::Api::Vulkan:
            return vulkan::Ready();
        default:
            return gl::PrepareContext();
        }
    }

    bool ContextReady()
    {
        switch (ps2x::video::api())
        {
        case ps2x::video::Api::Direct3D12:
            return d3d12::Ready();
        case ps2x::video::Api::Vulkan:
            return vulkan::Ready();
        default:
            return gl::ContextReady();
        }
    }

    void PublishShown(uint32_t texture, uint32_t width, uint32_t height)
    {
        std::lock_guard<std::mutex> lock(g_shownMutex);
        g_shown.texture = texture;
        g_shown.width = width;
        g_shown.height = height;
        ++g_shown.serial;
    }

    bool LatestShown(Shown &shown)
    {
        {
            std::lock_guard<std::mutex> lock(g_shownMutex);
            shown = g_shown;
        }
        if (ps2x::video::api() == ps2x::video::Api::OpenGL)
            gl::WaitForShown();
        return shown.texture != 0u;
    }

    struct Renderer::Impl
    {
        // What the caller is putting together.
        Batch pending;
        bool drawing = false; // the last command is a Draw that more vertices may join
        uint32_t nextSurface = 1;

        // Handed over.
        std::mutex mutex;
        std::condition_variable wake, taken;
        std::deque<Batch> queue;
        std::vector<Batch> spare;
        bool stopping = false;
        std::thread thread;

        // The renderer thread's.
        std::unique_ptr<Executor> executor;
        std::unordered_map<uint32_t, SurfaceInfo> surfaces;
        bool failed = false;
        int frameCopyWidth = 0, frameCopyHeight = 0; // of the executor's copy of the frame
        uint64_t draws = 0, passes = 0, batches = 0;

        void Run();
        void Execute(Batch &batch);
        SurfaceInfo *Find(uint32_t id);
        void DoResize(const Command &command);
        void DoFill(const Command &command, const Batch &batch);
        void DoDraw(const Pipeline &pipeline, size_t first, size_t count, const Command &command);
        void DoRead(const Command &command);
        void DoReadBack(const Command &command);
        void DoShow(const Command &command);

        Command &Add(Command::Type type)
        {
            drawing = false;
            pending.commands.emplace_back();
            pending.commands.back().type = type;
            return pending.commands.back();
        }
    };

    std::unique_ptr<Renderer> Renderer::Create()
    {
        if (!ContextReady())
            return nullptr;
        std::unique_ptr<Renderer> renderer(new Renderer());
        renderer->m_impl->thread = std::thread([impl = renderer->m_impl.get()]
                                               { impl->Run(); });
        return renderer;
    }

    Renderer::Renderer() : m_impl(new Impl())
    {
    }

    Renderer::~Renderer()
    {
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            m_impl->stopping = true;
        }
        m_impl->wake.notify_all();
        if (m_impl->thread.joinable())
            m_impl->thread.join();
    }

    uint32_t Renderer::NewSurface(SurfaceKind kind, int width, int height, int scaleX, int scaleY)
    {
        Command &command = m_impl->Add(Command::NewSurface);
        command.kind = kind;
        command.surface = m_impl->nextSurface++;
        command.width = width;
        command.height = height;
        command.scaleX = kind == SurfaceKind::Texture ? 1 : scaleX;
        command.scaleY = kind == SurfaceKind::Texture ? 1 : scaleY;
        return command.surface;
    }

    void Renderer::Resize(uint32_t surface, int width, int height)
    {
        Command &command = m_impl->Add(Command::Resize);
        command.surface = surface;
        command.width = width;
        command.height = height;
    }

    void Renderer::Release(uint32_t surface)
    {
        m_impl->Add(Command::Release).surface = surface;
    }

    void Renderer::SetTexture(uint32_t surface, int width, int height, const uint32_t *rgba)
    {
        Command &command = m_impl->Add(Command::SetTexture);
        command.surface = surface;
        command.width = width;
        command.height = height;
        command.first = m_impl->pending.blob.size();
        command.count = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        const uint8_t *bytes = reinterpret_cast<const uint8_t *>(rgba);
        m_impl->pending.blob.insert(m_impl->pending.blob.end(), bytes, bytes + command.count);
    }

    void Renderer::FillColour(uint32_t surface, int x, int y, int width, int height, const uint32_t *rgba)
    {
        Command &command = m_impl->Add(Command::FillColour);
        command.surface = surface;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
        command.first = m_impl->pending.blob.size();
        command.count = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        const uint8_t *bytes = reinterpret_cast<const uint8_t *>(rgba);
        m_impl->pending.blob.insert(m_impl->pending.blob.end(), bytes, bytes + command.count);
    }

    void Renderer::FillDepth(uint32_t surface, int x, int y, int width, int height, const float *depth)
    {
        Command &command = m_impl->Add(Command::FillDepth);
        command.surface = surface;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
        command.first = m_impl->pending.blob.size();
        command.count = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        const uint8_t *bytes = reinterpret_cast<const uint8_t *>(depth);
        m_impl->pending.blob.insert(m_impl->pending.blob.end(), bytes, bytes + command.count);
    }

    // Whether the primitive is blended by the alpha the frame holds in a
    // way only the shader can work out (DoDraw's Blend::FrameAlpha): all of
    // them but colour * that alpha + what is there, and none on a 24-bit
    // frame, whose alpha is one.
    static bool blendsByFrameAlpha(const Pipeline &pipeline)
    {
        return pipeline.abe && pipeline.csel == 1u && !pipeline.frameAlphaOne &&
               !(pipeline.asel == 0u && pipeline.bsel == 2u && pipeline.dsel == 1u);
    }

    void Renderer::Draw(const Pipeline &pipeline, const Vertex *vertices, size_t count)
    {
        Impl &impl = *m_impl;
        if (count == 0u)
            return;
        Batch &batch = impl.pending;
        // What is there times (1 + alpha) takes two passes that only come
        // out right a primitive at a time.
        // So does a destination alpha test, which sees the frame as it
        // was before the primitive, and a texture that is the surface
        // drawn into, which is the surface as the primitive before left it.
        // And blending by the frame's alpha, worked out from a copy of the
        // frame: the next primitive has to find what this one stored (text
        // drawn that way puts its shadow where its letters left the alpha
        // alone).
        const bool ownTexture = pipeline.textureMode == TextureSurface && pipeline.texture == pipeline.colour;
        const bool frameBlend = blendsByFrameAlpha(pipeline);
        const bool alone = (pipeline.abe && pipeline.dsel == 1u && pipeline.asel == 1u && pipeline.bsel != 1u) || pipeline.date || ownTexture ||
                           frameBlend;
        if (!impl.drawing || alone || std::memcmp(&batch.pipelines.back(), &pipeline, sizeof(Pipeline)) != 0)
        {
            Command &command = impl.Add(Command::Draw);
            command.first = batch.vertices.size();
            command.pipeline = static_cast<uint32_t>(batch.pipelines.size());
            batch.pipelines.push_back(pipeline);
            impl.drawing = true;
            if (pipeline.date || frameBlend)
            {
                // The pixels it can touch, for the copy of the frame.
                float x0 = vertices[0].x, y0 = vertices[0].y, x1 = x0, y1 = y0;
                for (size_t i = 1; i < count; ++i)
                {
                    x0 = std::min(x0, vertices[i].x);
                    y0 = std::min(y0, vertices[i].y);
                    x1 = std::max(x1, vertices[i].x);
                    y1 = std::max(y1, vertices[i].y);
                }
                command.x = std::max(static_cast<int>(std::floor(x0)), static_cast<int>(pipeline.scissor[0]));
                command.y = std::max(static_cast<int>(std::floor(y0)), static_cast<int>(pipeline.scissor[1]));
                command.width = std::min(static_cast<int>(std::ceil(x1)), pipeline.scissor[2] + 1) - command.x;
                command.height = std::min(static_cast<int>(std::ceil(y1)), pipeline.scissor[3] + 1) - command.y;
            }
        }
        Command &drawn = batch.commands.back();
        drawn.count += count;
        if (ownTexture)
        {
            for (size_t i = 0; i < count; ++i)
            {
                const float q = vertices[i].q != 0.0f ? vertices[i].q : 1.0f;
                const float u = vertices[i].s / q + static_cast<float>(pipeline.texOrigin[0]);
                const float v = vertices[i].t / q + static_cast<float>(pipeline.texOrigin[1]);
                // A coordinate that is no number bounds nothing by itself
                // (min and max pass it over): it may be anywhere.
                const float infinity = std::numeric_limits<float>::infinity();
                drawn.sampled[0] = u == u ? std::min(drawn.sampled[0], u) : -infinity;
                drawn.sampled[1] = v == v ? std::min(drawn.sampled[1], v) : -infinity;
                drawn.sampled[2] = u == u ? std::max(drawn.sampled[2], u) : infinity;
                drawn.sampled[3] = v == v ? std::max(drawn.sampled[3], v) : infinity;
            }
        }
        batch.vertices.insert(batch.vertices.end(), vertices, vertices + count);
        if (batch.vertices.size() >= 96000u)
            Flush();
    }

    void Renderer::Flush()
    {
        Impl &impl = *m_impl;
        if (impl.pending.empty())
            return;
        impl.drawing = false;
        {
            std::unique_lock<std::mutex> lock(impl.mutex);
            // The graphics thread far behind is a reason to wait for it
            // rather than to pile up frames of work.
            impl.taken.wait(lock, [&impl]
                            { return impl.queue.size() < 6u || impl.stopping; });
            impl.queue.push_back(std::move(impl.pending));
            if (!impl.spare.empty())
            {
                impl.pending = std::move(impl.spare.back());
                impl.spare.pop_back();
            }
            else
            {
                impl.pending = Batch{};
            }
        }
        impl.pending.clear();
        impl.wake.notify_one();
    }

    Reading Renderer::Read(uint32_t surface, int x, int y, int width, int height)
    {
        Reading reading;
        reading.m_state = std::make_shared<Reading::State>();
        Command &command = m_impl->Add(Command::Read);
        command.surface = surface;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
        command.reading = reading.m_state;
        Flush();
        return reading;
    }

    Reading Renderer::Show(uint32_t surface, int x, int y, int width, int height)
    {
        Reading reading;
        reading.m_state = std::make_shared<Reading::State>();
        Command &command = m_impl->Add(Command::Show);
        command.surface = surface;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
        command.reading = reading.m_state;
        Flush();
        return reading;
    }

    Reading Renderer::ReadBack(uint32_t surface, int x, int y, int width, int height)
    {
        Reading reading;
        reading.m_state = std::make_shared<Reading::State>();
        Command &command = m_impl->Add(Command::ReadBack);
        command.surface = surface;
        command.x = x;
        command.y = y;
        command.width = width;
        command.height = height;
        command.reading = reading.m_state;
        Flush();
        return reading;
    }

    void Renderer::Impl::Run()
    {
        switch (ps2x::video::api())
        {
        case ps2x::video::Api::Direct3D12:
            executor = d3d12::MakeExecutor();
            break;
        case ps2x::video::Api::Vulkan:
            executor = vulkan::MakeExecutor();
            break;
        default:
            executor = gl::MakeExecutor();
            break;
        }
        failed = !executor || !executor->Start();
        if (failed)
            std::fprintf(stderr, "[gs-gpu] the renderer could not start: nothing will be drawn by it\n");
        for (;;)
        {
            Batch batch;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this]
                          { return stopping || !queue.empty(); });
                if (queue.empty())
                    break;
                batch = std::move(queue.front());
                queue.pop_front();
            }
            taken.notify_all();
            Execute(batch);
            batch.clear();
            std::lock_guard<std::mutex> lock(mutex);
            if (spare.size() < 4u)
                spare.push_back(std::move(batch));
        }
        if (executor)
            executor->Stop();
    }

    SurfaceInfo *Renderer::Impl::Find(uint32_t id)
    {
        const auto found = surfaces.find(id);
        return found != surfaces.end() ? &found->second : nullptr;
    }

    void Renderer::Impl::DoResize(const Command &command)
    {
        SurfaceInfo *surface = Find(command.surface);
        if (!surface || (surface->width == command.width && surface->height == command.height))
            return;
        const SurfaceInfo old = *surface;
        surface->width = command.width;
        surface->height = command.height;
        executor->ResizeSurface(command.surface, old, *surface);
    }

    void Renderer::Impl::DoFill(const Command &command, const Batch &batch)
    {
        const SurfaceInfo *surface = Find(command.surface);
        const bool depth = command.type == Command::FillDepth;
        if (!surface || (surface->kind == SurfaceKind::Depth) != depth || surface->kind == SurfaceKind::Texture ||
            command.width <= 0 || command.height <= 0 || command.width > kScratchSize)
            return;
        executor->Fill(command.surface, *surface, depth, command.x, command.y, command.width, command.height,
                       batch.blob.data() + command.first);
    }

    void Renderer::Impl::DoDraw(const Pipeline &p, size_t first, size_t count, const Command &command)
    {
        if (p.ztst == 0u)
            return;
        const SurfaceInfo *colour = Find(p.colour);
        if (!colour || colour->kind != SurfaceKind::Colour)
            return;
        const SurfaceInfo *depthSurface = p.depth ? Find(p.depth) : nullptr;
        const bool depthUsed = depthSurface && depthSurface->kind == SurfaceKind::Depth && (p.ztst >= 2u || !p.zmask);
        const bool writesDepth = depthUsed && !p.zmask;

        // The alpha test: which pixels each pass keeps and what it writes of them.
        struct Pass
        {
            int alphaTest;
            bool rgb, alpha, depth;
        };
        Pass list[2];
        int listed = 0;
        const bool rgb = p.writeRgb != 0u, alpha = p.writeAlpha != 0u;
        if (!p.alphaTest || p.atst == 1u)
        {
            list[listed++] = {0, rgb, alpha, writesDepth};
        }
        else if (p.atst == 0u)
        {
            // Nothing passes: what a failing pixel still writes is all there is.
            if (p.afail == 1u)
                list[listed++] = {0, rgb, alpha, false};
            else if (p.afail == 2u)
                list[listed++] = {0, false, false, writesDepth};
            else if (p.afail == 3u)
                list[listed++] = {0, rgb, false, false};
        }
        else
        {
            switch (p.afail)
            {
            case 0u:
                list[listed++] = {1, rgb, alpha, writesDepth};
                break;
            case 1u:
                if (!writesDepth)
                {
                    list[listed++] = {0, rgb, alpha, false};
                }
                else
                {
                    list[listed++] = {1, rgb, alpha, true};
                    list[listed++] = {2, rgb, alpha, false};
                }
                break;
            case 2u:
                list[listed++] = {1, rgb, alpha, writesDepth};
                list[listed++] = {2, false, false, writesDepth};
                break;
            default:
                if (!writesDepth && !alpha)
                {
                    list[listed++] = {0, rgb, false, false};
                }
                else
                {
                    list[listed++] = {1, rgb, alpha, writesDepth};
                    list[listed++] = {2, rgb, false, false};
                }
                break;
            }
        }

        // Blending: the colour times x + y * alpha, plus (or minus, or
        // taken from) what is there times the same.
        enum class Blend
        {
            None,
            General,
            FrameAlphaAdd, // colour * the frame's alpha + what is there
            FrameAlpha,    // anything else by the frame's alpha: worked out by the shader from a copy of the frame
            OnePlusAlpha,  // what is there * (1 + alpha), less colour * alpha perhaps
        };
        Blend blend = Blend::None;
        BlendOp equation = BlendOp::Add;
        float sourceX = 1.0f, sourceY = 0.0f, destX = 0.0f, destY = 0.0f;
        int alphaFrom = p.csel == 2u ? 2 : 0;
        float fix = static_cast<float>(p.fix);
        bool lessColour = false;
        if (p.abe)
        {
            int x0 = p.dsel == 0u ? 1 : 0, x1 = (p.asel == 0u ? 1 : 0) - (p.bsel == 0u ? 1 : 0);
            int y0 = p.dsel == 1u ? 1 : 0, y1 = (p.asel == 1u ? 1 : 0) - (p.bsel == 1u ? 1 : 0);
            blend = Blend::General;
            if (p.csel == 1u)
            {
                if (!p.frameAlphaOne && x0 == 0 && x1 == 1 && y0 == 1 && y1 == 0)
                {
                    blend = Blend::FrameAlphaAdd;
                }
                else if (!p.frameAlphaOne)
                {
                    blend = Blend::FrameAlpha;
                }
                else
                {
                    // A 24-bit frame's alpha is 0x80 whatever is in it.
                    alphaFrom = 2;
                    fix = 128.0f;
                }
            }
            if (blend == Blend::General)
            {
                if (y0 == 1 && y1 == 1)
                {
                    blend = Blend::OnePlusAlpha;
                    lessColour = x1 < 0;
                }
                else if (x0 == 0 && x1 < 0)
                {
                    equation = BlendOp::ReverseSubtract;
                    x1 = 1;
                }
                else if (y0 == 0 && y1 < 0)
                {
                    equation = BlendOp::Subtract;
                    y1 = 1;
                }
                sourceX = static_cast<float>(x0);
                sourceY = static_cast<float>(x1);
                destX = static_cast<float>(y0);
                destY = static_cast<float>(y1);
                // A fixed alpha past one makes 1 - alpha a subtraction for every pixel.
                if (blend == Blend::General && equation == BlendOp::Add && alphaFrom == 2 && fix > 128.0f && y0 == 1 && y1 == -1)
                {
                    equation = BlendOp::Subtract;
                    destX = -1.0f;
                    destY = 1.0f;
                }
            }
        }
        // ...and the pixel's own alpha past one, for those pixels.
        const bool split = blend == Blend::General && equation == BlendOp::Add && alphaFrom == 0 && p.alphaOver && destX == 1.0f &&
                           destY == -1.0f;

        // The draws: each pass of the alpha test, as many times as the
        // blend takes.
        DrawCall call;
        const bool half = p.shuffle != 0u, high = half && ((p.shuffle - 1u) & 2u) != 0u; // a channel shuffle writes one half of the pixel
        const auto add = [&](const Pass &pass, const BlendState &state, bool writeRgb, bool writeAlpha, bool writeDepth, int output,
                             float sx, float sy, float dx, float dy, int alphaSplit)
        {
            DrawPass &made = call.passes[call.passCount++];
            made.blend = state;
            if (half)
                made.writeMask = high ? (WriteBlue | WriteAlpha) : (WriteRed | WriteGreen);
            else
                made.writeMask = static_cast<uint8_t>((writeRgb ? (WriteRed | WriteGreen | WriteBlue) : 0) | (writeAlpha ? WriteAlpha : 0));
            made.writeDepth = writeDepth ? 1u : 0u;
            made.alphaTest = pass.alphaTest;
            made.output = output;
            made.alphaSplit = alphaSplit;
            made.blendSource[0] = sx;
            made.blendSource[1] = sy;
            made.blendDest[0] = dx;
            made.blendDest[1] = dy;
        };
        const auto blended = [](BlendOp op, BlendFactor sourceColour, BlendFactor destColour, BlendFactor sourceAlpha, BlendFactor destAlpha)
        {
            BlendState state;
            state.enable = 1u;
            state.colourOp = op;
            state.sourceColour = sourceColour;
            state.destColour = destColour;
            state.sourceAlpha = sourceAlpha;
            state.destAlpha = destAlpha;
            return state;
        };
        for (int i = 0; i < listed; ++i)
        {
            const Pass &pass = list[i];
            if (!pass.rgb && !pass.alpha && !pass.depth)
                continue;
            switch (blend)
            {
            case Blend::None:
            case Blend::FrameAlpha: // the shader has blended it
                add(pass, BlendState{}, pass.rgb, pass.alpha, pass.depth, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0);
                break;
            case Blend::General:
            {
                const BlendState state = blended(equation, BlendFactor::One, BlendFactor::Source1Colour, BlendFactor::One, BlendFactor::Zero);
                if (!split)
                {
                    add(pass, state, pass.rgb, pass.alpha, pass.depth, 0, sourceX, sourceY, destX, destY, 0);
                    break;
                }
                add(pass, state, pass.rgb, pass.alpha, pass.depth, 0, sourceX, sourceY, destX, destY, 1);
                add(pass, blended(BlendOp::Subtract, BlendFactor::One, BlendFactor::Source1Colour, BlendFactor::One, BlendFactor::Zero),
                    pass.rgb, pass.alpha, pass.depth, 0, sourceX, sourceY, -1.0f, 1.0f, 2);
                break;
            }
            case Blend::FrameAlphaAdd:
                // The frame's alpha is 0x80 for one, which reads as a half:
                // added twice, the second time storing the pixel's own.
                if (pass.rgb)
                    add(pass, blended(BlendOp::Add, BlendFactor::DestAlpha, BlendFactor::One, BlendFactor::Zero, BlendFactor::One), true,
                        false, false, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0);
                add(pass, blended(BlendOp::Add, BlendFactor::DestAlpha, BlendFactor::One, BlendFactor::One, BlendFactor::Zero), pass.rgb,
                    pass.alpha, pass.depth, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0);
                break;
            case Blend::OnePlusAlpha:
                // More than what is there cannot be had from it in one
                // go: half the result first (which nothing along the way
                // can exceed), then that doubled.
                if (pass.rgb)
                    add(pass, blended(BlendOp::ReverseSubtract, BlendFactor::One, BlendFactor::Source1Colour, BlendFactor::Zero, BlendFactor::One),
                        true, false, false, 0, 0.0f, lessColour ? 0.5f : 0.0f, 0.5f, 0.5f, 0);
                add(pass, blended(BlendOp::Add, BlendFactor::DestColour, BlendFactor::One, BlendFactor::One, BlendFactor::Zero), pass.rgb,
                    pass.alpha, pass.depth, 1, 1.0f, 0.0f, 0.0f, 0.0f, 0);
                break;
            }
        }
        if (call.passCount == 0)
            return;

        call.colour = p.colour;
        call.depth = depthUsed ? p.depth : 0u;
        call.target = *colour;
        call.scissor[0] = p.scissor[0] * colour->scaleX;
        call.scissor[1] = p.scissor[1] * colour->scaleY;
        call.scissor[2] = (p.scissor[2] - p.scissor[0] + 1) * colour->scaleX;
        call.scissor[3] = (p.scissor[3] - p.scissor[1] + 1) * colour->scaleY;
        call.frameBlend = blend == Blend::FrameAlpha;
        call.depthTest = !depthUsed ? DepthTest::Off : p.ztst == 2u ? DepthTest::GreaterEqual : p.ztst == 3u ? DepthTest::Greater : DepthTest::Always;
        call.first = first;
        call.count = count;
        DrawUniforms &u = call.uniforms;
        u.toClip[0] = 2.0f / static_cast<float>(colour->width);
        u.toClip[1] = 2.0f / static_cast<float>(colour->height);
        u.toClip[2] = -1.0f;
        u.toClip[3] = -1.0f;

        // Part of the surface being drawn into, copied where the shader can
        // read it (it may not read what it writes): the same pixels at the
        // same place in a texture at least as large.
        const int pixelsWide = colour->width * colour->scaleX, pixelsHigh = colour->height * colour->scaleY;
        auto copyFrame = [&](int left, int top, int right, int bottom)
        {
            frameCopyWidth = std::max(frameCopyWidth, pixelsWide);
            frameCopyHeight = std::max(frameCopyHeight, pixelsHigh);
            left = std::max(left * colour->scaleX, 0);
            top = std::max(top * colour->scaleY, 0);
            right = std::min(right * colour->scaleX, pixelsWide);
            bottom = std::min(bottom * colour->scaleY, pixelsHigh);
            executor->CopyFrame(p.colour, frameCopyWidth, frameCopyHeight, left, top, right, bottom);
        };

        const SurfaceInfo *texture = p.textureMode != TextureNone ? Find(p.texture) : nullptr;
        const bool ownTexture = texture && p.textureMode == TextureSurface && p.texture == p.colour;
        if (ownTexture)
        {
            // What of the frame the primitive can read: its coordinates as
            // the wrap mode takes them (surfaceCoordinate in the shader),
            // however far the coordinates themselves go. Clamped, they stay
            // within the texture or the region; repeated, they are anywhere
            // in the texture once they leave it. (A triangle with a vertex
            // whose S/Q is infinite had a rectangle that could not be made
            // a whole number: nothing was copied, and the shader read what
            // the copy held from some primitive before.)
            const auto reach = [](float from, float to, int origin, int mode, int size, int low, int high, int limit, int &first, int &last)
            {
                double least = 0.0, most = static_cast<double>(size);
                if (mode == 2)
                {
                    least = static_cast<double>(low);
                    most = static_cast<double>(high) + 1.0;
                }
                if (limit > 0)
                    most = std::min(most, static_cast<double>(limit));
                double a = static_cast<double>(from) - origin, b = static_cast<double>(to) - origin;
                if (mode == 1 || mode == 2)
                {
                    a = std::min(std::max(a, least), most);
                    b = std::min(std::max(b, least), most);
                }
                else if (!(a >= least && b <= most))
                {
                    a = least;
                    b = most;
                }
                first = static_cast<int>(std::floor(a)) + origin - 2;
                last = static_cast<int>(std::ceil(b)) + origin + 2;
            };
            int left, top, right, bottom;
            reach(command.sampled[0], command.sampled[2], p.texOrigin[0], p.wrapU, p.texSize[0], p.region[0], p.region[1], p.texExtent[0], left, right);
            reach(command.sampled[1], command.sampled[3], p.texOrigin[1], p.wrapV, p.texSize[1], p.region[2], p.region[3], p.texExtent[1], top, bottom);
            copyFrame(left, top, right, bottom);
        }
        if (texture)
        {
            call.textured = true;
            call.texture = p.texture;
            call.ownTexture = ownTexture;
            call.linear = p.linear != 0u;
            u.textureMode = p.textureMode;
            u.linear = p.linear;
            u.tfx = p.tfx;
            u.tcc = p.tcc;
            u.shuffle = p.shuffle == 0u ? 0 : 1 + static_cast<int>((p.shuffle - 1u) & 1u);
            u.wrap[0] = p.wrapU;
            u.wrap[1] = p.wrapV;
            for (int i = 0; i < 4; ++i)
                u.region[i] = p.region[i];
            u.texSize[0] = p.texSize[0];
            u.texSize[1] = p.texSize[1];
            u.texOrigin[0] = p.texOrigin[0];
            u.texOrigin[1] = p.texOrigin[1];
            u.texExtent[0] = p.texExtent[0];
            u.texExtent[1] = p.texExtent[1];
            if (ownTexture)
            {
                u.surfaceTexel[0] = static_cast<float>(colour->scaleX) / static_cast<float>(frameCopyWidth);
                u.surfaceTexel[1] = static_cast<float>(colour->scaleY) / static_cast<float>(frameCopyHeight);
            }
            else
            {
                u.surfaceTexel[0] = 1.0f / static_cast<float>(std::max(texture->width, 1));
                u.surfaceTexel[1] = 1.0f / static_cast<float>(std::max(texture->height, 1));
            }
            u.texAlphaFixed = p.texAlphaFixed;
            u.ta0 = static_cast<float>(p.ta0);
            u.aem = p.aem;
        }
        else
        {
            u.textureMode = TextureNone;
        }
        u.fog = p.fge;
        u.fogColour[0] = static_cast<float>(p.fogR);
        u.fogColour[1] = static_cast<float>(p.fogG);
        u.fogColour[2] = static_cast<float>(p.fogB);
        u.atst = p.atst;
        u.aref = static_cast<float>(p.aref);
        u.blendAlpha = alphaFrom;
        u.fix = fix;
        u.pabe = p.abe && p.pabe && ((blend == Blend::General && equation == BlendOp::Add) || blend == Blend::FrameAlpha) ? 1 : 0;
        u.fba = p.fba && !p.frameAlphaOne ? 1 : 0;
        if (blend == Blend::FrameAlpha)
            u.frameBlend = 1 + p.asel + 3 * p.bsel + 9 * p.dsel;
        const bool tested = p.date && !p.frameAlphaOne;
        if ((tested || blend == Blend::FrameAlpha) && command.width > 0 && command.height > 0)
        {
            copyFrame(command.x, command.y, command.x + command.width, command.y + command.height);
            call.frame = true;
            u.date = tested ? (p.datm ? 2 : 1) : 0;
        }

        ++draws;
        passes += static_cast<uint64_t>(call.passCount);
        executor->Draw(call);
    }

    namespace
    {
        void finish(Reading::State &state, std::vector<uint8_t> &pixels, uint32_t width, uint32_t height, bool good)
        {
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                state.pixels.swap(pixels);
                state.width = width;
                state.height = height;
                state.good = good;
                state.done = true;
            }
            state.ready.notify_all();
        }
    }

    void Renderer::Impl::DoRead(const Command &command)
    {
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        bool good = false;
        const SurfaceInfo *surface = failed ? nullptr : Find(command.surface);
        if (surface && surface->kind == SurfaceKind::Colour && command.width > 0 && command.height > 0)
        {
            width = static_cast<uint32_t>(command.width * surface->scaleX);
            height = static_cast<uint32_t>(command.height * surface->scaleY);
            pixels.assign(static_cast<size_t>(width) * height * 4u, 0u);
            // What of it the surface has; the rest stays black.
            const int x = command.x * surface->scaleX, y = command.y * surface->scaleY;
            const int has = std::min(static_cast<int>(height), surface->height * surface->scaleY - y);
            const int across = std::min(static_cast<int>(width), surface->width * surface->scaleX - x);
            if (has > 0 && across > 0 && x >= 0 && y >= 0)
            {
                executor->ReadColour(command.surface, x, y, across, has, pixels.data(), static_cast<int>(width));
                good = true;
            }
        }
        finish(*command.reading, pixels, width, height, good);
    }

    // The game's pixels of a surface.
    void Renderer::Impl::DoReadBack(const Command &command)
    {
        std::vector<uint8_t> pixels;
        bool good = false;
        const SurfaceInfo *surface = failed ? nullptr : Find(command.surface);
        const int width = command.width, height = command.height;
        if (surface && surface->kind != SurfaceKind::Texture && width > 0 && height > 0 && command.x >= 0 && command.y >= 0 &&
            command.x + width <= surface->width && command.y + height <= surface->height && width <= kScratchSize)
        {
            pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);
            if (surface->kind == SurfaceKind::Depth)
                executor->ReadBackDepth(command.surface, *surface, command.x, command.y, width, height, reinterpret_cast<float *>(pixels.data()));
            else if (surface->scaleX == 1 && surface->scaleY == 1)
                executor->ReadColour(command.surface, command.x, command.y, width, height, pixels.data(), width);
            else
                executor->ReadBackColour(command.surface, *surface, command.x, command.y, width, height, pixels.data());
            good = true;
        }
        finish(*command.reading, pixels, static_cast<uint32_t>(width), static_cast<uint32_t>(height), good);
    }

    // Part of a surface made the picture the window draws next.
    void Renderer::Impl::DoShow(const Command &command)
    {
        bool good = false;
        uint32_t width = 0, height = 0;
        const SurfaceInfo *surface = failed ? nullptr : Find(command.surface);
        if (surface && surface->kind == SurfaceKind::Colour && command.width > 0 && command.height > 0)
        {
            width = static_cast<uint32_t>(command.width * surface->scaleX);
            height = static_cast<uint32_t>(command.height * surface->scaleY);
            // What of it the surface has; the rest stays black.
            const int x = command.x * surface->scaleX, y = command.y * surface->scaleY;
            int across = std::min(static_cast<int>(width), surface->width * surface->scaleX - x);
            int down = std::min(static_cast<int>(height), surface->height * surface->scaleY - y);
            if (x < 0 || y < 0)
                across = down = 0;
            executor->Show(command.surface, x, y, across, down, width, height);
            good = true;
        }
        std::vector<uint8_t> none;
        finish(*command.reading, none, width, height, good);
    }

    void Renderer::Impl::Execute(Batch &batch)
    {
        if (failed)
        {
            for (const Command &command : batch.commands)
            {
                if (command.type == Command::Read)
                    DoRead(command);
                else if (command.type == Command::ReadBack)
                    DoReadBack(command);
                else if (command.type == Command::Show)
                    DoShow(command);
            }
            return;
        }
        ++batches;
        executor->BeginBatch(batch.vertices.data(), batch.vertices.size());
        for (const Command &command : batch.commands)
        {
            switch (command.type)
            {
            case Command::NewSurface:
            {
                SurfaceInfo surface;
                surface.kind = command.kind;
                surface.width = command.width;
                surface.height = command.height;
                surface.scaleX = command.scaleX;
                surface.scaleY = command.scaleY;
                surfaces[command.surface] = surface;
                executor->CreateSurface(command.surface, surface);
                break;
            }
            case Command::Resize:
                DoResize(command);
                break;
            case Command::Release:
                if (Find(command.surface))
                {
                    executor->ReleaseSurface(command.surface);
                    surfaces.erase(command.surface);
                }
                break;
            case Command::SetTexture:
                if (SurfaceInfo *surface = Find(command.surface); surface && surface->kind == SurfaceKind::Texture)
                {
                    const bool sameSize = surface->width == command.width && surface->height == command.height;
                    surface->width = command.width;
                    surface->height = command.height;
                    executor->SetTexture(command.surface, command.width, command.height, sameSize, batch.blob.data() + command.first);
                }
                break;
            case Command::FillColour:
            case Command::FillDepth:
                DoFill(command, batch);
                break;
            case Command::Draw:
                DoDraw(batch.pipelines[command.pipeline], command.first, command.count, command);
                break;
            case Command::Read:
                DoRead(command);
                break;
            case Command::ReadBack:
                DoReadBack(command);
                break;
            case Command::Show:
                DoShow(command);
                break;
            }
        }
        executor->EndBatch();
        static const bool stats = std::getenv("PS2X_GS_STATS") != nullptr;
        if (stats && (batches % 2000u) == 0u)
            std::fprintf(stderr, "[gs-gpu] %llu batches, %llu draws, %llu passes, %zu surfaces\n", static_cast<unsigned long long>(batches),
                         static_cast<unsigned long long>(draws), static_cast<unsigned long long>(passes), surfaces.size());
    }
}

#endif
