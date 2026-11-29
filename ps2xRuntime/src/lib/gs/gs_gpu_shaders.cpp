// The GS renderer's shaders: see gs_gpu_shaders.h, and gs_gpu_renderer.cpp
// for what they are given.
//
// tools/gs_shaders.py reads the R"GLSL( ... )GLSL" texts here by their names.

#include "gs_gpu_shaders.h"

namespace GSGpu::shaders
{
    // PS2X_BLOCKS (Vulkan, and Direct3D through it): uniforms are one block
    // at set 0, textures have a set and a binding each (the same number,
    // which is the register the HLSL has them at), varyings have
    // locations, clip space has depth from 0 and a surface is sampled
    // without derivatives (it has one level; HLSL will not take a gradient
    // in a branch).
    const char *const kPrelude = R"GLSL(
#ifdef PS2X_BLOCKS
#define BEGIN_UNIFORMS(name) layout(std140, set = 0, binding = 0) uniform name {
#define U(type, name) type name;
#define END_UNIFORMS };
#define TEXTURE(slot, name) layout(set = slot, binding = slot) uniform sampler2D name;
#define VARYING_IN(slot) layout(location = slot) in
#define VARYING_OUT(slot) layout(location = slot) out
#define VERTEX_ID gl_VertexIndex
#define CLIP_Z(z) (z)
#define SURFACE_TEXEL(t, uv) textureLod(t, uv, 0.0)
#else
#define BEGIN_UNIFORMS(name)
#define U(type, name) uniform type name;
#define END_UNIFORMS
#define TEXTURE(slot, name) uniform sampler2D name;
#define VARYING_IN(slot) in
#define VARYING_OUT(slot) out
#define VERTEX_ID gl_VertexID
#define CLIP_Z(z) ((z) * 2.0 - 1.0)
#define SURFACE_TEXEL(t, uv) texture(t, uv)
#endif
)GLSL";

    const char *const kDrawUniforms = R"GLSL(
BEGIN_UNIFORMS(DrawUniforms)
U(vec4, uToClip)
U(vec3, uFogColour)
U(float, uTa0)
U(ivec4, uRegion)       // MINU, MAXU, MINV, MAXV
U(ivec2, uWrap)
U(ivec2, uTexSize)
U(ivec2, uTexOrigin)
U(ivec2, uTexExtent)
U(vec2, uSurfaceTexel)  // one over the surface's size
U(vec2, uBlendSource)   // the colour is multiplied by x + y * alpha
U(vec2, uBlendDest)     // and what is there by x + y * alpha
U(float, uAref)
U(float, uFix)
U(int, uTextureMode)    // 0 none, 1 texels, 2 surface
U(int, uLinear)
U(int, uTfx)
U(int, uTcc)
U(int, uTexAlphaFixed)
U(int, uShuffle)        // 1 both halves of the texel are its red and green, 2 its blue and alpha
U(int, uAem)
U(int, uFog)
U(int, uAlphaTest)      // 0 none, 1 keep what passes, 2 keep what fails
U(int, uAtst)
U(int, uOutput)         // 0 the colour, 1 white
U(int, uBlendAlpha)     // 0 the pixel's alpha, 2 uFix
U(int, uPabe)
U(int, uFba)
U(int, uAlphaSplit)     // 0 all, 1 only pixels whose blending alpha is at most one, 2 only the others
U(int, uDate)           // 0 none, 1 draw where the frame's alpha is below 0x80, 2 where it is not
U(int, uFrameBlend)     // 1 + A + 3 B + 9 D of (A - B) * the frame's alpha + D: 0 the colour, 1 what is there, 2 nothing
END_UNIFORMS
)GLSL";

    const char *const kDrawVertex = R"GLSL(
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aTexture;
layout(location = 2) in vec4 aColour;
layout(location = 3) in float aFog;
noperspective VARYING_OUT(0) vec3 vTexture;
noperspective VARYING_OUT(1) vec4 vColour;
noperspective VARYING_OUT(2) float vFog;
invariant gl_Position;
void main()
{
    gl_Position = vec4(aPosition.xy * uToClip.xy + uToClip.zw, CLIP_Z(aPosition.z), 1.0);
    vTexture = aTexture;
    vColour = aColour;
    vFog = aFog;
}
)GLSL";

    const char *const kDrawFragment = R"GLSL(
noperspective VARYING_IN(0) vec3 vTexture;
noperspective VARYING_IN(1) vec4 vColour;
noperspective VARYING_IN(2) float vFog;
layout(location = 0, index = 0) out vec4 oColour;
layout(location = 0, index = 1) out vec4 oFactor;

TEXTURE(1, uTexture)
TEXTURE(2, uFrame)      // a copy of what is being drawn into, for uDate and uFrameBlend

int wrapTexel(int c, int mode, int size, int low, int high)
{
    if (mode == 0)
        return c & (size - 1);
    if (mode == 1)
        return clamp(c, 0, size - 1);
    if (mode == 2)
        return clamp(c, low, high);
    return (c & low) | high;
}

vec4 texelAt(ivec2 c)
{
    c = ivec2(wrapTexel(c.x, uWrap.x, uTexSize.x, uRegion.x, uRegion.y),
              wrapTexel(c.y, uWrap.y, uTexSize.y, uRegion.z, uRegion.w));
    // The image may start before the texture's first texel where REPEAT
    // brings the far side in: its texels are in the order the coordinates
    // have them.
    c -= uTexOrigin;
    if (uWrap.x == 0)
        c.x &= uTexSize.x - 1;
    if (uWrap.y == 0)
        c.y &= uTexSize.y - 1;
    c = clamp(c, ivec2(0), uTexExtent - ivec2(1));
    return floor(texelFetch(uTexture, c, 0) * 255.0 + 0.5);
}

float surfaceCoordinate(float c, int mode, float size, float low, float high, float limit)
{
    float edge = uLinear != 0 ? 0.5 : 0.001;
    if (mode == 1)
        c = clamp(c, edge, size - edge);
    else if (mode == 2)
        c = clamp(c, low + edge, high + 1.0 - edge);
    else
        c = mod(c, size);
    if (limit > 0.0)
        c = min(c, limit - edge);
    return c;
}

void main()
{
    vec4 vertex = floor(vColour * 255.0 + 0.02);
    vec3 rgb = vertex.rgb;
    float a = vertex.a;
    if (uTextureMode != 0)
    {
        vec2 uv = vTexture.xy / vTexture.z;
        vec4 t;
        if (uTextureMode == 1)
        {
            if (uLinear != 0)
            {
                vec2 st = uv - 0.5;
                vec2 first = floor(st);
                vec2 f = floor((st - first) * 256.0 + 0.5) / 256.0;
                ivec2 i = ivec2(first);
                vec4 upper = floor(mix(texelAt(i), texelAt(i + ivec2(1, 0)), f.x) + 0.5);
                vec4 lower = floor(mix(texelAt(i + ivec2(0, 1)), texelAt(i + ivec2(1, 1)), f.x) + 0.5);
                t = floor(mix(upper, lower, f.y) + 0.5);
            }
            else
            {
                t = texelAt(ivec2(uv));
            }
        }
        else
        {
            uv = vec2(surfaceCoordinate(uv.x, uWrap.x, float(uTexSize.x), float(uRegion.x), float(uRegion.y), float(uTexExtent.x)),
                      surfaceCoordinate(uv.y, uWrap.y, float(uTexSize.y), float(uRegion.z), float(uRegion.w), float(uTexExtent.y)));
            t = floor(SURFACE_TEXEL(uTexture, (uv + vec2(uTexOrigin)) * uSurfaceTexel) * 255.0 + 0.5);
        }
        if (uTexAlphaFixed != 0)
            t.a = (uAem != 0 && t.rgb == vec3(0.0)) ? 0.0 : uTa0;
        if (uShuffle == 1)
            t = t.rgrg;
        else if (uShuffle == 2)
            t = t.baba;
        float va = a;
        if (uTfx == 0)
        {
            rgb = min(floor(t.rgb * rgb / 128.0), 255.0);
            a = uTcc != 0 ? min(floor(t.a * va / 128.0), 255.0) : va;
        }
        else if (uTfx == 1)
        {
            rgb = t.rgb;
            a = uTcc != 0 ? t.a : va;
        }
        else
        {
            rgb = min(floor(t.rgb * rgb / 128.0) + va, 255.0);
            a = uTcc != 0 ? (uTfx == 2 ? min(t.a + va, 255.0) : t.a) : va;
        }
    }
    if (uFog != 0)
    {
        float f = floor(vFog + 0.02);
        rgb = floor(f * rgb / 256.0) + floor((255.0 - f) * uFogColour / 256.0);
    }
    if (uDate != 0)
    {
        bool set = texelFetch(uFrame, ivec2(gl_FragCoord.xy), 0).a >= 0.5;
        if (set != (uDate == 2))
            discard;
    }
    if (uAlphaTest != 0)
    {
        bool pass = uAtst == 2 ? a < uAref : uAtst == 3 ? a <= uAref : uAtst == 4 ? a == uAref
                  : uAtst == 5 ? a >= uAref : uAtst == 6 ? a > uAref : a != uAref;
        if (pass != (uAlphaTest == 1))
            discard;
    }
#ifdef PS2X_FRAME_BLEND
    if (!(uPabe != 0 && a < 128.0))
    {
        // Blended by the alpha the frame holds: no blend of the card's has
        // that for a factor (0x80 is one), so it is worked out here from
        // the copy, as the GS does it, and stored as it is. (A program of
        // its own, so that every other draw pays nothing for it.)
        vec4 there = texelFetch(uFrame, ivec2(gl_FragCoord.xy), 0);
        vec3 held = floor(there.rgb * 255.0 + 0.5);
        float heldAlpha = floor(there.a * 255.0 + 0.5);
        int selA = (uFrameBlend - 1) % 3, selB = ((uFrameBlend - 1) / 3) % 3, selD = (uFrameBlend - 1) / 9;
        vec3 termA = selA == 0 ? rgb : selA == 1 ? held : vec3(0.0);
        vec3 termB = selB == 0 ? rgb : selB == 1 ? held : vec3(0.0);
        vec3 termD = selD == 0 ? rgb : selD == 1 ? held : vec3(0.0);
        rgb = clamp(floor((termA - termB) * heldAlpha / 128.0) + termD, 0.0, 255.0);
    }
#endif
    float alpha = (uBlendAlpha == 0 ? a : uFix) / 128.0;
    if (uAlphaSplit != 0 && (alpha > 1.0) != (uAlphaSplit == 2))
        discard;
    float source = max(uBlendSource.x + uBlendSource.y * alpha, 0.0);
    float dest = clamp(uBlendDest.x + uBlendDest.y * alpha, 0.0, 1.0);
    if (uPabe != 0 && a < 128.0)
    {
        source = 1.0;
        dest = 0.0;
    }
    float stored = (uFba != 0 && a < 128.0) ? a + 128.0 : a;
    if (uOutput == 1)
        oColour = vec4(1.0, 1.0, 1.0, stored / 255.0);
    else
        oColour = vec4(rgb * source / 255.0, stored / 255.0);
    oFactor = vec4(dest);
}
)GLSL";

    // A rectangle of a surface from a texture of pixels brought from
    // elsewhere, each repeated: colour, or depth from its red. With
    // PS2X_BLOCKS also from every so many texels of a larger source (a
    // read-back at the game's size), and filtered (a picture for the
    // window).
    const char *const kFillUniforms = R"GLSL(
#ifdef PS2X_BLOCKS
layout(std140, set = 0, binding = 0) uniform FillUniforms
{
    vec4 uRect;
    vec2 uSize;
    vec2 uStep;
    vec2 uOrigin;
    vec2 uTexel;
    int uMode;
};
#else
uniform vec4 uRect;
uniform vec2 uSize;
uniform int uDepth;
#endif
)GLSL";

    const char *const kFillVertex = R"GLSL(
noperspective VARYING_OUT(0) vec2 vTexel;
void main()
{
    vec2 corner = vec2(float(VERTEX_ID & 1), float((VERTEX_ID >> 1) & 1));
    gl_Position = vec4(mix(uRect.xy, uRect.zw, corner), 0.0, 1.0);
    vTexel = corner * uSize;
}
)GLSL";

    const char *const kFillFragment = R"GLSL(
noperspective VARYING_IN(0) vec2 vTexel;
layout(location = 0) out vec4 oColour;
TEXTURE(1, uSource)
void main()
{
#ifdef PS2X_BLOCKS
    vec4 t = uMode == 2 ? textureLod(uSource, (vTexel * uStep + uOrigin) * uTexel, 0.0)
                        : texelFetch(uSource, ivec2(floor(vTexel) * uStep + uOrigin), 0);
    oColour = t;
    gl_FragDepth = uMode == 1 ? t.r : 0.0;
#else
    vec4 t = texelFetch(uSource, ivec2(vTexel), 0);
    oColour = t;
    gl_FragDepth = uDepth != 0 ? t.r : 0.0;
#endif
}
)GLSL";

    namespace
    {
        std::string source(const char *defines, const char *uniforms, const char *body)
        {
            std::string text = "#version 330 core\n";
            text += defines ? defines : "";
            text += kPrelude;
            text += uniforms;
            text += body;
            return text;
        }
    }

    std::string DrawVertexSource(const char *defines) { return source(defines, kDrawUniforms, kDrawVertex); }
    std::string DrawFragmentSource(const char *defines) { return source(defines, kDrawUniforms, kDrawFragment); }
    std::string FillVertexSource(const char *defines) { return source(defines, kFillUniforms, kFillVertex); }
    std::string FillFragmentSource(const char *defines) { return source(defines, kFillUniforms, kFillFragment); }
}
