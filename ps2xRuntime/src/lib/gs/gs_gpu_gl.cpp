// The GS renderer's draws carried out with OpenGL: see gs_gpu_internal.h,
// and gs_gpu_renderer.cpp for what the draws are.
//
// OpenGL 3.3 core, through the loader and the window library raylib is
// built with. raylib's window owns a context on the main thread; a second
// one, sharing with it, belongs to the renderer's thread.

#include "gs_gpu_internal.h"

#if defined(PLATFORM_VITA) || defined(__ANDROID__) || defined(PS2X_GS_NO_GPU)

namespace GSGpu::gl
{
    bool PrepareContext() { return false; }
    bool ContextReady() { return false; }
    void WaitForShown() {}
    std::unique_ptr<Executor> MakeExecutor() { return nullptr; }
}

#else

#include "gs_gpu_shaders.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#define GLFW_INCLUDE_NONE
#include "external/glfw/include/GLFW/glfw3.h"
#include "external/glad.h"

namespace GSGpu::gl
{
    namespace
    {
        std::atomic<GLFWwindow *> g_context{nullptr};

        // The picture is drawn in the renderer's context and used in the
        // window's, and commands flushed are not commands finished: each
        // comes with a fence set after its last command, for the window to
        // wait on before it takes the texture. The fence of the latest
        // picture belongs to whoever takes it out of g_shownFence: the
        // window, which waits on it and deletes it, or the renderer's
        // thread putting the next one in, which deletes the one nobody
        // waited for. A later fence stands for the earlier pictures too.
        std::atomic<GLsync> g_shownFence{nullptr};

        GLenum blendOp(BlendOp op)
        {
            return op == BlendOp::Subtract ? GL_FUNC_SUBTRACT : op == BlendOp::ReverseSubtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD;
        }

        GLenum blendFactor(BlendFactor factor)
        {
            switch (factor)
            {
            case BlendFactor::Zero:
                return GL_ZERO;
            case BlendFactor::One:
                return GL_ONE;
            case BlendFactor::Source1Colour:
                return GL_SRC1_COLOR;
            case BlendFactor::DestColour:
                return GL_DST_COLOR;
            case BlendFactor::DestAlpha:
                return GL_DST_ALPHA;
            }
            return GL_ONE;
        }

        class GlExecutor final : public Executor
        {
        public:
            bool Start() override;
            void Stop() override;
            void BeginBatch(const Vertex *vertices, size_t count) override;
            void EndBatch() override;
            void CreateSurface(uint32_t id, const SurfaceInfo &info) override;
            void ResizeSurface(uint32_t id, const SurfaceInfo &from, const SurfaceInfo &to) override;
            void ReleaseSurface(uint32_t id) override;
            void SetTexture(uint32_t id, int width, int height, bool sameSize, const uint8_t *rgba) override;
            void Fill(uint32_t id, const SurfaceInfo &info, bool depth, int x, int y, int width, int height, const uint8_t *pixels) override;
            void CopyFrame(uint32_t colour, int copyWidth, int copyHeight, int left, int top, int right, int bottom) override;
            void Draw(const DrawCall &call) override;
            void ReadColour(uint32_t id, int x, int y, int width, int height, uint8_t *out, int rowPixels) override;
            void ReadBackColour(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, uint8_t *out) override;
            void ReadBackDepth(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, float *out) override;
            void Show(uint32_t id, int x, int y, int across, int down, uint32_t width, uint32_t height) override;

        private:
            std::unordered_map<uint32_t, GLuint> textures; // by surface
            std::unordered_map<uint64_t, GLuint> framebuffers;
            GLuint program = 0, frameBlendProgram = 0, fillProgram = 0;
            GLuint vertexArray = 0, vertexBuffer = 0;
            GLuint nearest = 0, linear = 0;
            GLuint scratchColour = 0, scratchDepth = 0, scratchFramebuffer = 0;
            std::vector<float> readDepth;
            struct
            {
                GLuint texture = 0, framebuffer = 0;
                int width = 0, height = 0;
            } shownAs[2], frameCopy;
            int shownNext = 0;
            // The draw program's uniforms, and those of the one that blends by
            // the frame's alpha (the same shader with PS2X_FRAME_BLEND).
            struct DrawAt
            {
                GLint toClip, texture, textureMode, linear, tfx, tcc, wrap, region, texSize, texOrigin, texExtent, surfaceTexel,
                    texAlphaFixed, ta0, aem, fog, fogColour, alphaTest, atst, aref, output, blendSource, blendDest, blendAlpha, fix,
                    pabe, fba, frame, date, frameBlend, alphaSplit, shuffle;
                int alphaSplitSet = 0; // what uAlphaSplit holds
            } drawAt{}, frameBlendAt{};
            struct
            {
                GLint rect, size, source, depth;
            } fillAt{};

            GLuint Compile(const std::string &vertex, const std::string &fragment, const char *name);
            GLuint TextureOf(uint32_t id) const;
            GLuint Allocate(const SurfaceInfo &info);
            GLuint FramebufferFor(uint32_t colour, uint32_t depth);
            void ForgetFramebuffersOf(uint32_t surface);
        };

        GLuint GlExecutor::Compile(const std::string &vertex, const std::string &fragment, const char *name)
        {
            auto stage = [name](GLenum kind, const std::string &text) -> GLuint
            {
                const GLuint shader = glCreateShader(kind);
                const char *source = text.c_str();
                glShaderSource(shader, 1, &source, nullptr);
                glCompileShader(shader);
                GLint good = 0;
                glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
                if (!good)
                {
                    char log[2048] = "";
                    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                    std::fprintf(stderr, "[gs-gpu] %s %s shader: %s\n", name, kind == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
                    glDeleteShader(shader);
                    return 0;
                }
                return shader;
            };
            const GLuint vs = stage(GL_VERTEX_SHADER, vertex);
            const GLuint fs = stage(GL_FRAGMENT_SHADER, fragment);
            if (!vs || !fs)
                return 0;
            const GLuint linked = glCreateProgram();
            glAttachShader(linked, vs);
            glAttachShader(linked, fs);
            glLinkProgram(linked);
            glDeleteShader(vs);
            glDeleteShader(fs);
            GLint good = 0;
            glGetProgramiv(linked, GL_LINK_STATUS, &good);
            if (!good)
            {
                char log[2048] = "";
                glGetProgramInfoLog(linked, sizeof(log), nullptr, log);
                std::fprintf(stderr, "[gs-gpu] %s program: %s\n", name, log);
                glDeleteProgram(linked);
                return 0;
            }
            return linked;
        }

        bool GlExecutor::Start()
        {
            glfwMakeContextCurrent(g_context.load());
            if (!glfwGetCurrentContext())
                return false;
            program = Compile(shaders::DrawVertexSource(""), shaders::DrawFragmentSource(""), "draw");
            frameBlendProgram = Compile(shaders::DrawVertexSource(""), shaders::DrawFragmentSource("#define PS2X_FRAME_BLEND 1\n"),
                                        "draw, blended by the frame's alpha");
            fillProgram = Compile(shaders::FillVertexSource(""), shaders::FillFragmentSource(""), "fill");
            if (!program || !frameBlendProgram || !fillProgram)
                return false;
            const auto locate = [](DrawAt &at, GLuint program)
            {
#define PS2X_UNIFORM(field, name) at.field = glGetUniformLocation(program, name)
                PS2X_UNIFORM(toClip, "uToClip");
                PS2X_UNIFORM(texture, "uTexture");
                PS2X_UNIFORM(textureMode, "uTextureMode");
                PS2X_UNIFORM(linear, "uLinear");
                PS2X_UNIFORM(tfx, "uTfx");
                PS2X_UNIFORM(tcc, "uTcc");
                PS2X_UNIFORM(wrap, "uWrap");
                PS2X_UNIFORM(region, "uRegion");
                PS2X_UNIFORM(texSize, "uTexSize");
                PS2X_UNIFORM(texOrigin, "uTexOrigin");
                PS2X_UNIFORM(texExtent, "uTexExtent");
                PS2X_UNIFORM(surfaceTexel, "uSurfaceTexel");
                PS2X_UNIFORM(texAlphaFixed, "uTexAlphaFixed");
                PS2X_UNIFORM(ta0, "uTa0");
                PS2X_UNIFORM(aem, "uAem");
                PS2X_UNIFORM(fog, "uFog");
                PS2X_UNIFORM(fogColour, "uFogColour");
                PS2X_UNIFORM(alphaTest, "uAlphaTest");
                PS2X_UNIFORM(atst, "uAtst");
                PS2X_UNIFORM(aref, "uAref");
                PS2X_UNIFORM(output, "uOutput");
                PS2X_UNIFORM(blendSource, "uBlendSource");
                PS2X_UNIFORM(blendDest, "uBlendDest");
                PS2X_UNIFORM(blendAlpha, "uBlendAlpha");
                PS2X_UNIFORM(fix, "uFix");
                PS2X_UNIFORM(pabe, "uPabe");
                PS2X_UNIFORM(fba, "uFba");
                PS2X_UNIFORM(frame, "uFrame");
                PS2X_UNIFORM(date, "uDate");
                PS2X_UNIFORM(frameBlend, "uFrameBlend");
                PS2X_UNIFORM(alphaSplit, "uAlphaSplit");
                PS2X_UNIFORM(shuffle, "uShuffle");
#undef PS2X_UNIFORM
            };
            locate(drawAt, program);
            locate(frameBlendAt, frameBlendProgram);
            fillAt.rect = glGetUniformLocation(fillProgram, "uRect");
            fillAt.size = glGetUniformLocation(fillProgram, "uSize");
            fillAt.source = glGetUniformLocation(fillProgram, "uSource");
            fillAt.depth = glGetUniformLocation(fillProgram, "uDepth");

            glGenVertexArrays(1, &vertexArray);
            glBindVertexArray(vertexArray);
            glGenBuffers(1, &vertexBuffer);
            glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void *>(offsetof(Vertex, x)));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void *>(offsetof(Vertex, s)));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), reinterpret_cast<const void *>(offsetof(Vertex, r)));
            glEnableVertexAttribArray(3);
            glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<const void *>(offsetof(Vertex, fog)));

            auto sampler = [](GLenum filter)
            {
                GLuint made = 0;
                glGenSamplers(1, &made);
                glSamplerParameteri(made, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter));
                glSamplerParameteri(made, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
                glSamplerParameteri(made, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glSamplerParameteri(made, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                return made;
            };
            nearest = sampler(GL_NEAREST);
            linear = sampler(GL_LINEAR);

            glGenTextures(1, &scratchColour);
            glBindTexture(GL_TEXTURE_2D, scratchColour);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kScratchSize, kScratchSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glGenTextures(1, &scratchDepth);
            glBindTexture(GL_TEXTURE_2D, scratchDepth);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, kScratchSize, kScratchSize, 0, GL_RED, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glGenFramebuffers(1, &scratchFramebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, scratchFramebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scratchColour, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);

            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glDisable(GL_CULL_FACE);
            glDisable(GL_DITHER);
            glDepthRange(0.0, 1.0);
            return glGetError() == GL_NO_ERROR;
        }

        void GlExecutor::Stop()
        {
            glfwMakeContextCurrent(nullptr);
        }

        void GlExecutor::BeginBatch(const Vertex *vertices, size_t count)
        {
            if (count == 0u)
                return;
            glBindVertexArray(vertexArray);
            glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(count * sizeof(Vertex)), vertices, GL_STREAM_DRAW);
        }

        void GlExecutor::EndBatch()
        {
            glFlush();
        }

        GLuint GlExecutor::TextureOf(uint32_t id) const
        {
            const auto found = textures.find(id);
            return found != textures.end() ? found->second : 0u;
        }

        GLuint GlExecutor::Allocate(const SurfaceInfo &info)
        {
            GLuint texture = 0;
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            if (info.kind == SurfaceKind::Depth)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, info.pixelsWide(), info.pixelsHigh(), 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
            else
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, info.pixelsWide(), info.pixelsHigh(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            return texture;
        }

        // A frame buffer object for a colour surface, a depth surface or both.
        GLuint GlExecutor::FramebufferFor(uint32_t colour, uint32_t depth)
        {
            const uint64_t key = (static_cast<uint64_t>(colour) << 32) | depth;
            const auto found = framebuffers.find(key);
            if (found != framebuffers.end())
                return found->second;
            GLuint made = 0;
            glGenFramebuffers(1, &made);
            glBindFramebuffer(GL_FRAMEBUFFER, made);
            if (const GLuint texture = colour ? TextureOf(colour) : 0u)
            {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                glDrawBuffer(GL_COLOR_ATTACHMENT0);
                glReadBuffer(GL_COLOR_ATTACHMENT0);
            }
            else
            {
                glDrawBuffer(GL_NONE);
                glReadBuffer(GL_NONE);
            }
            if (const GLuint texture = depth ? TextureOf(depth) : 0u)
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, texture, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                std::fprintf(stderr, "[gs-gpu] frame buffer of surfaces %u and %u is not complete\n", colour, depth);
            framebuffers.emplace(key, made);
            return made;
        }

        void GlExecutor::ForgetFramebuffersOf(uint32_t surface)
        {
            for (auto entry = framebuffers.begin(); entry != framebuffers.end();)
            {
                if (static_cast<uint32_t>(entry->first >> 32) == surface || static_cast<uint32_t>(entry->first) == surface)
                {
                    glDeleteFramebuffers(1, &entry->second);
                    entry = framebuffers.erase(entry);
                }
                else
                {
                    ++entry;
                }
            }
        }

        void GlExecutor::CreateSurface(uint32_t id, const SurfaceInfo &info)
        {
            textures[id] = Allocate(info);
            if (info.kind == SurfaceKind::Texture)
                return;
            const bool depth = info.kind == SurfaceKind::Depth;
            glBindFramebuffer(GL_FRAMEBUFFER, depth ? FramebufferFor(0, id) : FramebufferFor(id, 0));
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClearDepth(0.0);
            glClear(depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT);
        }

        void GlExecutor::ResizeSurface(uint32_t id, const SurfaceInfo &old, const SurfaceInfo &now)
        {
            const GLuint oldTexture = TextureOf(id);
            const bool depth = old.kind == SurfaceKind::Depth;
            const GLuint from = depth ? FramebufferFor(0, id) : FramebufferFor(id, 0);
            // The old texture stays attached to `from` until that is forgotten.
            framebuffers.erase(depth ? static_cast<uint64_t>(id) : static_cast<uint64_t>(id) << 32);
            ForgetFramebuffersOf(id);
            textures[id] = Allocate(now);
            const GLuint to = depth ? FramebufferFor(0, id) : FramebufferFor(id, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, to);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClearDepth(0.0);
            glClear(depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT);
            const int width = std::min(old.width, now.width) * old.scaleX, height = std::min(old.height, now.height) * old.scaleY;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
            glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &from);
            glDeleteTextures(1, &oldTexture);
        }

        void GlExecutor::ReleaseSurface(uint32_t id)
        {
            ForgetFramebuffersOf(id);
            const GLuint texture = TextureOf(id);
            glDeleteTextures(1, &texture);
            textures.erase(id);
        }

        void GlExecutor::SetTexture(uint32_t id, int width, int height, bool sameSize, const uint8_t *rgba)
        {
            glBindTexture(GL_TEXTURE_2D, TextureOf(id));
            if (sameSize)
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            else
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        }

        void GlExecutor::Fill(uint32_t id, const SurfaceInfo &info, bool depth, int x, int y, int width, int height, const uint8_t *pixels)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, depth ? FramebufferFor(0, id) : FramebufferFor(id, 0));
            glViewport(0, 0, info.width * info.scaleX, info.height * info.scaleY);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            if (depth)
            {
                glEnable(GL_DEPTH_TEST);
                glDepthFunc(GL_ALWAYS);
                glDepthMask(GL_TRUE);
            }
            else
            {
                glDisable(GL_DEPTH_TEST);
            }
            glUseProgram(fillProgram);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, depth ? scratchDepth : scratchColour);
            glBindSampler(0, nearest);
            glUniform1i(fillAt.source, 0);
            glUniform1i(fillAt.depth, depth ? 1 : 0);
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                if (depth)
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, rows, GL_RED, GL_FLOAT, pixels + static_cast<size_t>(done) * width * 4u);
                else
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, rows, GL_RGBA, GL_UNSIGNED_BYTE,
                                    pixels + static_cast<size_t>(done) * width * 4u);
                const float toClipX = 2.0f / static_cast<float>(info.width), toClipY = 2.0f / static_cast<float>(info.height);
                const float x0 = static_cast<float>(x) * toClipX - 1.0f, x1 = static_cast<float>(x + width) * toClipX - 1.0f;
                const float y0 = static_cast<float>(y + done) * toClipY - 1.0f, y1 = static_cast<float>(y + done + rows) * toClipY - 1.0f;
                glUniform4f(fillAt.rect, x0, y0, x1, y1);
                glUniform2f(fillAt.size, static_cast<float>(width), static_cast<float>(rows));
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
        }

        // Part of the surface being drawn into, copied where the shader can
        // read it (it may not read what it writes): the same pixels at the
        // same place in a texture at least as large.
        void GlExecutor::CopyFrame(uint32_t colour, int copyWidth, int copyHeight, int left, int top, int right, int bottom)
        {
            if (frameCopy.texture == 0u || frameCopy.width < copyWidth || frameCopy.height < copyHeight)
            {
                if (frameCopy.texture == 0u)
                {
                    glGenTextures(1, &frameCopy.texture);
                    glGenFramebuffers(1, &frameCopy.framebuffer);
                }
                frameCopy.width = std::max(frameCopy.width, copyWidth);
                frameCopy.height = std::max(frameCopy.height, copyHeight);
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, frameCopy.texture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, frameCopy.width, frameCopy.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                glBindFramebuffer(GL_FRAMEBUFFER, frameCopy.framebuffer);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, frameCopy.texture, 0);
                glActiveTexture(GL_TEXTURE0);
            }
            if (left < right && top < bottom)
            {
                glDisable(GL_SCISSOR_TEST);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, FramebufferFor(colour, 0u));
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frameCopy.framebuffer);
                glBlitFramebuffer(left, top, right, bottom, left, top, right, bottom, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            }
        }

        void GlExecutor::Draw(const DrawCall &call)
        {
            const DrawUniforms &u = call.uniforms;
            glBindFramebuffer(GL_FRAMEBUFFER, FramebufferFor(call.colour, call.depth));
            glViewport(0, 0, call.target.width * call.target.scaleX, call.target.height * call.target.scaleY);
            glEnable(GL_SCISSOR_TEST);
            glScissor(call.scissor[0], call.scissor[1], call.scissor[2], call.scissor[3]);
            DrawAt &at = call.frameBlend ? frameBlendAt : drawAt;
            glUseProgram(call.frameBlend ? frameBlendProgram : program);
            glUniform4f(at.toClip, u.toClip[0], u.toClip[1], u.toClip[2], u.toClip[3]);

            if (call.textured)
            {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, call.ownTexture ? frameCopy.texture : TextureOf(call.texture));
                glBindSampler(0, call.linear ? linear : nearest);
                glUniform1i(at.texture, 0);
                glUniform1i(at.textureMode, u.textureMode);
                glUniform1i(at.linear, u.linear);
                glUniform1i(at.tfx, u.tfx);
                glUniform1i(at.tcc, u.tcc);
                glUniform1i(at.shuffle, u.shuffle);
                glUniform2i(at.wrap, u.wrap[0], u.wrap[1]);
                glUniform4i(at.region, u.region[0], u.region[1], u.region[2], u.region[3]);
                glUniform2i(at.texSize, u.texSize[0], u.texSize[1]);
                glUniform2i(at.texOrigin, u.texOrigin[0], u.texOrigin[1]);
                glUniform2i(at.texExtent, u.texExtent[0], u.texExtent[1]);
                glUniform2f(at.surfaceTexel, u.surfaceTexel[0], u.surfaceTexel[1]);
                glUniform1i(at.texAlphaFixed, u.texAlphaFixed);
                glUniform1f(at.ta0, u.ta0);
                glUniform1i(at.aem, u.aem);
            }
            else
            {
                glUniform1i(at.textureMode, TextureNone);
            }
            glUniform1i(at.fog, u.fog);
            glUniform3f(at.fogColour, u.fogColour[0], u.fogColour[1], u.fogColour[2]);
            glUniform1i(at.atst, u.atst);
            glUniform1f(at.aref, u.aref);
            glUniform1i(at.blendAlpha, u.blendAlpha);
            glUniform1f(at.fix, u.fix);
            glUniform1i(at.pabe, u.pabe);
            glUniform1i(at.fba, u.fba);
            if (call.frame)
            {
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, frameCopy.texture);
                glBindSampler(1, nearest);
                glActiveTexture(GL_TEXTURE0);
                glUniform1i(at.frame, 1);
                glUniform1i(at.date, u.date);
                if (call.frameBlend)
                    glUniform1i(at.frameBlend, u.frameBlend);
            }
            else
            {
                glUniform1i(at.date, 0);
            }

            if (call.depthTest != DepthTest::Off)
            {
                glEnable(GL_DEPTH_TEST);
                glDepthFunc(call.depthTest == DepthTest::GreaterEqual ? GL_GEQUAL
                                                                      : (call.depthTest == DepthTest::Greater ? GL_GREATER : GL_ALWAYS));
            }
            else
            {
                glDisable(GL_DEPTH_TEST);
            }

            for (int i = 0; i < call.passCount; ++i)
            {
                const DrawPass &pass = call.passes[i];
                glUniform1i(at.alphaTest, pass.alphaTest);
                if (pass.blend.enable)
                {
                    glEnable(GL_BLEND);
                    glBlendEquationSeparate(blendOp(pass.blend.colourOp), GL_FUNC_ADD);
                    glBlendFuncSeparate(blendFactor(pass.blend.sourceColour), blendFactor(pass.blend.destColour),
                                        blendFactor(pass.blend.sourceAlpha), blendFactor(pass.blend.destAlpha));
                }
                else
                {
                    glDisable(GL_BLEND);
                }
                glUniform1i(at.output, pass.output);
                glUniform2f(at.blendSource, pass.blendSource[0], pass.blendSource[1]);
                glUniform2f(at.blendDest, pass.blendDest[0], pass.blendDest[1]);
                if (at.alphaSplitSet != pass.alphaSplit)
                {
                    at.alphaSplitSet = pass.alphaSplit;
                    glUniform1i(at.alphaSplit, pass.alphaSplit);
                }
                glColorMask((pass.writeMask & WriteRed) != 0, (pass.writeMask & WriteGreen) != 0, (pass.writeMask & WriteBlue) != 0,
                            (pass.writeMask & WriteAlpha) != 0);
                glDepthMask(pass.writeDepth ? GL_TRUE : GL_FALSE);
                glDrawArrays(GL_TRIANGLES, static_cast<GLint>(call.first), static_cast<GLsizei>(call.count));
            }
        }

        void GlExecutor::ReadColour(uint32_t id, int x, int y, int width, int height, uint8_t *out, int rowPixels)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, FramebufferFor(id, 0));
            glPixelStorei(GL_PACK_ROW_LENGTH, static_cast<GLint>(rowPixels));
            glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, out);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        }

        // Scaled down into the scratch texture and read from there.
        void GlExecutor::ReadBackColour(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, uint8_t *out)
        {
            const int sx = info.scaleX, sy = info.scaleY;
            glDisable(GL_SCISSOR_TEST);
            const GLuint from = FramebufferFor(id, 0);
            for (int done = 0; done < height; done += kScratchSize)
            {
                const int rows = std::min(height - done, kScratchSize);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratchFramebuffer);
                glBlitFramebuffer(x * sx, (y + done) * sy, (x + width) * sx, (y + done + rows) * sy, 0, 0, width, rows, GL_COLOR_BUFFER_BIT,
                                  GL_LINEAR);
                glBindFramebuffer(GL_FRAMEBUFFER, scratchFramebuffer);
                glReadPixels(0, 0, width, rows, GL_RGBA, GL_UNSIGNED_BYTE, out + static_cast<size_t>(done) * width * 4u);
            }
        }

        // Read at full size, and one in every so many kept.
        void GlExecutor::ReadBackDepth(uint32_t id, const SurfaceInfo &info, int x, int y, int width, int height, float *out)
        {
            const int sx = info.scaleX, sy = info.scaleY;
            glDisable(GL_SCISSOR_TEST);
            readDepth.resize(static_cast<size_t>(width) * sx * static_cast<size_t>(height) * sy);
            glBindFramebuffer(GL_FRAMEBUFFER, FramebufferFor(0, id));
            glReadPixels(x * sx, y * sy, width * sx, height * sy, GL_DEPTH_COMPONENT, GL_FLOAT, readDepth.data());
            for (int row = 0; row < height; ++row)
            {
                const float *from = readDepth.data() + (static_cast<size_t>(row) * sy + sy / 2) * (static_cast<size_t>(width) * sx);
                for (int column = 0; column < width; ++column)
                    *out++ = from[static_cast<size_t>(column) * sx + sx / 2];
            }
        }

        // Part of a surface copied to the texture the window draws next, made
        // opaque (the frame buffer's alpha is the game's business), and handed
        // over once the card has been told all of it.
        void GlExecutor::Show(uint32_t id, int x, int y, int across, int down, uint32_t width, uint32_t height)
        {
            auto &target = shownAs[shownNext];
            if (target.texture == 0u || target.width != static_cast<int>(width) || target.height != static_cast<int>(height))
            {
                if (target.texture == 0u)
                {
                    glGenTextures(1, &target.texture);
                    glGenFramebuffers(1, &target.framebuffer);
                }
                target.width = static_cast<int>(width);
                target.height = static_cast<int>(height);
                glBindTexture(GL_TEXTURE_2D, target.texture);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, target.width, target.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
            }
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            if (across > 0 && down > 0)
            {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, FramebufferFor(id, 0));
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
                glBlitFramebuffer(x, y, x + across, y + down, 0, 0, across, down, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
                glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
                glClear(GL_COLOR_BUFFER_BIT);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            }
            // The fence, then the flush that sends it and the picture on
            // their way (a wait in another context needs it sent).
            const GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            if (const GLsync unused = g_shownFence.exchange(fence, std::memory_order_acq_rel))
                glDeleteSync(unused);
            PublishShown(target.texture, width, height);
            shownNext ^= 1;
        }
    }

    bool PrepareContext()
    {
        if (g_context.load())
            return true;
        GLFWwindow *shown = glfwGetCurrentContext();
        if (!shown)
            return false;
        glfwDefaultWindowHints();
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#if defined(__APPLE__)
        glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif
        GLFWwindow *hidden = glfwCreateWindow(16, 16, "gs", nullptr, shown);
        glfwDefaultWindowHints();
        glfwMakeContextCurrent(shown);
        if (!hidden)
        {
            std::fprintf(stderr, "[gs-gpu] no second GL context: drawing in software\n");
            return false;
        }
        g_context.store(hidden);
        return true;
    }

    bool ContextReady()
    {
        return g_context.load() != nullptr;
    }

    // The card is given time to finish the picture: a window that drew at
    // once had the texture as it was two pictures before, whenever it got
    // there first. The renderer's thread is not held up.
    void WaitForShown()
    {
        if (const GLsync fence = g_shownFence.exchange(nullptr, std::memory_order_acq_rel))
        {
            glWaitSync(fence, 0, GL_TIMEOUT_IGNORED);
            glDeleteSync(fence);
        }
    }

    std::unique_ptr<Executor> MakeExecutor()
    {
        return std::make_unique<GlExecutor>();
    }
}

#endif
