// Made by tools/gs_shaders.py from gs_gpu_shaders.cpp: do not edit.

static const char kDrawVertexHlsl[] = R"HLSL(cbuffer DrawUniforms : register(b0)
{
    float4 _26_uToClip : packoffset(c0);
    float3 _26_uFogColour : packoffset(c1);
    float _26_uTa0 : packoffset(c1.w);
    int4 _26_uRegion : packoffset(c2);
    int2 _26_uWrap : packoffset(c3);
    int2 _26_uTexSize : packoffset(c3.z);
    int2 _26_uTexOrigin : packoffset(c4);
    int2 _26_uTexExtent : packoffset(c4.z);
    float2 _26_uSurfaceTexel : packoffset(c5);
    float2 _26_uBlendSource : packoffset(c5.z);
    float2 _26_uBlendDest : packoffset(c6);
    float _26_uAref : packoffset(c6.z);
    float _26_uFix : packoffset(c6.w);
    int _26_uTextureMode : packoffset(c7);
    int _26_uLinear : packoffset(c7.y);
    int _26_uTfx : packoffset(c7.z);
    int _26_uTcc : packoffset(c7.w);
    int _26_uTexAlphaFixed : packoffset(c8);
    int _26_uShuffle : packoffset(c8.y);
    int _26_uAem : packoffset(c8.z);
    int _26_uFog : packoffset(c8.w);
    int _26_uAlphaTest : packoffset(c9);
    int _26_uAtst : packoffset(c9.y);
    int _26_uOutput : packoffset(c9.z);
    int _26_uBlendAlpha : packoffset(c9.w);
    int _26_uPabe : packoffset(c10);
    int _26_uFba : packoffset(c10.y);
    int _26_uAlphaSplit : packoffset(c10.z);
    int _26_uDate : packoffset(c10.w);
    int _26_uFrameBlend : packoffset(c11);
};


static float4 gl_Position;
static float3 aPosition;
static float3 vTexture;
static float3 aTexture;
static float4 vColour;
static float4 aColour;
static float vFog;
static float aFog;

struct SPIRV_Cross_Input
{
    float3 aPosition : TEXCOORD0;
    float3 aTexture : TEXCOORD1;
    float4 aColour : TEXCOORD2;
    float aFog : TEXCOORD3;
};

struct SPIRV_Cross_Output
{
    noperspective float3 vTexture : TEXCOORD0;
    noperspective float4 vColour : TEXCOORD1;
    noperspective float vFog : TEXCOORD2;
    precise float4 gl_Position : SV_Position;
};

void vert_main()
{
    float2 _31 = aPosition.xy * _26_uToClip.xy;
    float2 _35 = _31 + _26_uToClip.zw;
    float _41 = _35.x;
    float _42 = _35.y;
    float4 _43 = float4(_41, _42, aPosition.z, 1.0f);
    gl_Position = _43;
    vTexture = aTexture;
    vColour = aColour;
    vFog = aFog;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    aPosition = stage_input.aPosition;
    aTexture = stage_input.aTexture;
    aColour = stage_input.aColour;
    aFog = stage_input.aFog;
    vert_main();
    SPIRV_Cross_Output stage_output;
    stage_output.gl_Position = gl_Position;
    stage_output.vTexture = vTexture;
    stage_output.vColour = vColour;
    stage_output.vFog = vFog;
    return stage_output;
}
)HLSL";

static const char kDrawFragmentHlsl[] = R"HLSL(cbuffer DrawUniforms : register(b0)
{
    float4 _77_uToClip : packoffset(c0);
    float3 _77_uFogColour : packoffset(c1);
    float _77_uTa0 : packoffset(c1.w);
    int4 _77_uRegion : packoffset(c2);
    int2 _77_uWrap : packoffset(c3);
    int2 _77_uTexSize : packoffset(c3.z);
    int2 _77_uTexOrigin : packoffset(c4);
    int2 _77_uTexExtent : packoffset(c4.z);
    float2 _77_uSurfaceTexel : packoffset(c5);
    float2 _77_uBlendSource : packoffset(c5.z);
    float2 _77_uBlendDest : packoffset(c6);
    float _77_uAref : packoffset(c6.z);
    float _77_uFix : packoffset(c6.w);
    int _77_uTextureMode : packoffset(c7);
    int _77_uLinear : packoffset(c7.y);
    int _77_uTfx : packoffset(c7.z);
    int _77_uTcc : packoffset(c7.w);
    int _77_uTexAlphaFixed : packoffset(c8);
    int _77_uShuffle : packoffset(c8.y);
    int _77_uAem : packoffset(c8.z);
    int _77_uFog : packoffset(c8.w);
    int _77_uAlphaTest : packoffset(c9);
    int _77_uAtst : packoffset(c9.y);
    int _77_uOutput : packoffset(c9.z);
    int _77_uBlendAlpha : packoffset(c9.w);
    int _77_uPabe : packoffset(c10);
    int _77_uFba : packoffset(c10.y);
    int _77_uAlphaSplit : packoffset(c10.z);
    int _77_uDate : packoffset(c10.w);
    int _77_uFrameBlend : packoffset(c11);
};

Texture2D<float4> uTexture : register(t1);
SamplerState _uTexture_sampler : register(s1);
Texture2D<float4> uFrame : register(t2);
SamplerState _uFrame_sampler : register(s2);

static float4 gl_FragCoord;
static float4 vColour;
static float3 vTexture;
static float vFog;
static float4 oColour;
static float4 oFactor;

struct SPIRV_Cross_Input
{
    noperspective float3 vTexture : TEXCOORD0;
    noperspective float4 vColour : TEXCOORD1;
    noperspective float vFog : TEXCOORD2;
    float4 gl_FragCoord : SV_Position;
};

struct SPIRV_Cross_Output
{
    float4 oColour : SV_Target0;
    float4 oFactor : SV_Target1;
};

float mod(float x, float y)
{
    return x - y * floor(x / y);
}

float2 mod(float2 x, float2 y)
{
    return x - y * floor(x / y);
}

float3 mod(float3 x, float3 y)
{
    return x - y * floor(x / y);
}

float4 mod(float4 x, float4 y)
{
    return x - y * floor(x / y);
}

int wrapTexel(int c, int mode, int size, int low, int high)
{
    if (mode == 0)
    {
        return c & (size - 1);
    }
    if (mode == 1)
    {
        return clamp(c, 0, size - 1);
    }
    if (mode == 2)
    {
        return clamp(c, low, high);
    }
    return (c & low) | high;
}

float4 texelAt(inout int2 c)
{
    int param = c.x;
    int param_1 = _77_uWrap.x;
    int param_2 = _77_uTexSize.x;
    int param_3 = _77_uRegion.x;
    int param_4 = _77_uRegion.y;
    int param_5 = c.y;
    int param_6 = _77_uWrap.y;
    int param_7 = _77_uTexSize.y;
    int param_8 = _77_uRegion.z;
    int param_9 = _77_uRegion.w;
    c = int2(wrapTexel(param, param_1, param_2, param_3, param_4), wrapTexel(param_5, param_6, param_7, param_8, param_9));
    c -= _77_uTexOrigin;
    if (_77_uWrap.x == 0)
    {
        c.x &= (_77_uTexSize.x - 1);
    }
    if (_77_uWrap.y == 0)
    {
        c.y &= (_77_uTexSize.y - 1);
    }
    c = clamp(c, int2(0, 0), _77_uTexExtent - int2(1, 1));
    return floor((uTexture.Load(int3(c, 0)) * 255.0f) + 0.5f.xxxx);
}

float surfaceCoordinate(inout float c, int mode, float size, float low, float high, float limit)
{
    float edge = (_77_uLinear != 0) ? 0.5f : 0.001000000047497451305389404296875f;
    if (mode == 1)
    {
        c = clamp(c, edge, size - edge);
    }
    else
    {
        if (mode == 2)
        {
            c = clamp(c, low + edge, (high + 1.0f) - edge);
        }
        else
        {
            c = mod(c, size);
        }
    }
    if (limit > 0.0f)
    {
        c = min(c, limit - edge);
    }
    return c;
}

void frag_main()
{
    float4 vertex = floor((vColour * 255.0f) + 0.0199999995529651641845703125f.xxxx);
    float3 rgb = vertex.xyz;
    float a = vertex.w;
    if (_77_uTextureMode != 0)
    {
        float2 uv = vTexture.xy / vTexture.z.xx;
        float4 t;
        if (_77_uTextureMode == 1)
        {
            if (_77_uLinear != 0)
            {
                float2 st = uv - 0.5f.xx;
                float2 first = floor(st);
                float2 f = floor(((st - first) * 256.0f) + 0.5f.xx) / 256.0f.xx;
                int2 i = int2(first);
                int2 param = i;
                float4 _291 = texelAt(param);
                int2 param_1 = i + int2(1, 0);
                float4 _296 = texelAt(param_1);
                float4 upper = floor(lerp(_291, _296, f.x.xxxx) + 0.5f.xxxx);
                int2 param_2 = i + int2(0, 1);
                float4 _309 = texelAt(param_2);
                int2 param_3 = i + int2(1, 1);
                float4 _313 = texelAt(param_3);
                float4 lower = floor(lerp(_309, _313, f.x.xxxx) + 0.5f.xxxx);
                t = floor(lerp(upper, lower, f.y.xxxx) + 0.5f.xxxx);
            }
            else
            {
                int2 param_4 = int2(uv);
                float4 _335 = texelAt(param_4);
                t = _335;
            }
        }
        else
        {
            float param_5 = uv.x;
            int param_6 = _77_uWrap.x;
            float param_7 = float(_77_uTexSize.x);
            float param_8 = float(_77_uRegion.x);
            float param_9 = float(_77_uRegion.y);
            float param_10 = float(_77_uTexExtent.x);
            float _359 = surfaceCoordinate(param_5, param_6, param_7, param_8, param_9, param_10);
            float param_11 = uv.y;
            int param_12 = _77_uWrap.y;
            float param_13 = float(_77_uTexSize.y);
            float param_14 = float(_77_uRegion.z);
            float param_15 = float(_77_uRegion.w);
            float param_16 = float(_77_uTexExtent.y);
            float _382 = surfaceCoordinate(param_11, param_12, param_13, param_14, param_15, param_16);
            uv = float2(_359, _382);
            t = floor((uTexture.SampleLevel(_uTexture_sampler, (uv + float2(_77_uTexOrigin)) * _77_uSurfaceTexel, 0.0f) * 255.0f) + 0.5f.xxxx);
        }
        if (_77_uTexAlphaFixed != 0)
        {
            bool _409 = _77_uAem != 0;
            bool _418;
            if (_409)
            {
                _418 = all(bool3(t.xyz.x == 0.0f.xxx.x, t.xyz.y == 0.0f.xxx.y, t.xyz.z == 0.0f.xxx.z));
            }
            else
            {
                _418 = _409;
            }
            float _419;
            if (_418)
            {
                _419 = 0.0f;
            }
            else
            {
                _419 = _77_uTa0;
            }
            t.w = _419;
        }
        if (_77_uShuffle == 1)
        {
            t = t.xyxy;
        }
        else
        {
            if (_77_uShuffle == 2)
            {
                t = t.zwzw;
            }
        }
        float va = a;
        if (_77_uTfx == 0)
        {
            rgb = min(floor((t.xyz * rgb) / 128.0f.xxx), 255.0f.xxx);
            float _466;
            if (_77_uTcc != 0)
            {
                _466 = min(floor((t.w * va) / 128.0f), 255.0f);
            }
            else
            {
                _466 = va;
            }
            a = _466;
        }
        else
        {
            if (_77_uTfx == 1)
            {
                rgb = t.xyz;
                float _490;
                if (_77_uTcc != 0)
                {
                    _490 = t.w;
                }
                else
                {
                    _490 = va;
                }
                a = _490;
            }
            else
            {
                rgb = min(floor((t.xyz * rgb) / 128.0f.xxx) + va.xxx, 255.0f.xxx);
                float _514;
                if (_77_uTcc != 0)
                {
                    float _520;
                    if (_77_uTfx == 2)
                    {
                        _520 = min(t.w + va, 255.0f);
                    }
                    else
                    {
                        _520 = t.w;
                    }
                    _514 = _520;
                }
                else
                {
                    _514 = va;
                }
                a = _514;
            }
        }
    }
    if (_77_uFog != 0)
    {
        float f_1 = floor(vFog + 0.0199999995529651641845703125f);
        rgb = floor((rgb * f_1) / 256.0f.xxx) + floor((_77_uFogColour * (255.0f - f_1)) / 256.0f.xxx);
    }
    if (_77_uDate != 0)
    {
        bool set = uFrame.Load(int3(int2(gl_FragCoord.xy), 0)).w >= 0.5f;
        if (set != (_77_uDate == 2))
        {
            discard;
        }
    }
    if (_77_uAlphaTest != 0)
    {
        bool _599;
        if (_77_uAtst == 2)
        {
            _599 = a < _77_uAref;
        }
        else
        {
            bool _611;
            if (_77_uAtst == 3)
            {
                _611 = a <= _77_uAref;
            }
            else
            {
                bool _622;
                if (_77_uAtst == 4)
                {
                    _622 = a == _77_uAref;
                }
                else
                {
                    bool _633;
                    if (_77_uAtst == 5)
                    {
                        _633 = a >= _77_uAref;
                    }
                    else
                    {
                        bool _644;
                        if (_77_uAtst == 6)
                        {
                            _644 = a > _77_uAref;
                        }
                        else
                        {
                            _644 = a != _77_uAref;
                        }
                        _633 = _644;
                    }
                    _622 = _633;
                }
                _611 = _622;
            }
            _599 = _611;
        }
        bool _pass = _599;
        if (_pass != (_77_uAlphaTest == 1))
        {
            discard;
        }
    }
    float _674;
    if (_77_uBlendAlpha == 0)
    {
        _674 = a;
    }
    else
    {
        _674 = _77_uFix;
    }
    float alpha = _674 / 128.0f;
    bool _687 = _77_uAlphaSplit != 0;
    bool _696;
    if (_687)
    {
        _696 = (alpha > 1.0f) != (_77_uAlphaSplit == 2);
    }
    else
    {
        _696 = _687;
    }
    if (_696)
    {
        discard;
    }
    float source = max(_77_uBlendSource.x + (_77_uBlendSource.y * alpha), 0.0f);
    float dest = clamp(_77_uBlendDest.x + (_77_uBlendDest.y * alpha), 0.0f, 1.0f);
    if ((_77_uPabe != 0) && (a < 128.0f))
    {
        source = 1.0f;
        dest = 0.0f;
    }
    float _737;
    if ((_77_uFba != 0) && (a < 128.0f))
    {
        _737 = a + 128.0f;
    }
    else
    {
        _737 = a;
    }
    float stored = _737;
    if (_77_uOutput == 1)
    {
        oColour = float4(1.0f, 1.0f, 1.0f, stored / 255.0f);
    }
    else
    {
        oColour = float4((rgb * source) / 255.0f.xxx, stored / 255.0f);
    }
    oFactor = dest.xxxx;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    gl_FragCoord = stage_input.gl_FragCoord;
    gl_FragCoord.w = 1.0 / gl_FragCoord.w;
    vColour = stage_input.vColour;
    vTexture = stage_input.vTexture;
    vFog = stage_input.vFog;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.oColour = oColour;
    stage_output.oFactor = oFactor;
    return stage_output;
}
)HLSL";

static const char kDrawFrameBlendFragmentHlsl[] = R"HLSL(cbuffer DrawUniforms : register(b0)
{
    float4 _77_uToClip : packoffset(c0);
    float3 _77_uFogColour : packoffset(c1);
    float _77_uTa0 : packoffset(c1.w);
    int4 _77_uRegion : packoffset(c2);
    int2 _77_uWrap : packoffset(c3);
    int2 _77_uTexSize : packoffset(c3.z);
    int2 _77_uTexOrigin : packoffset(c4);
    int2 _77_uTexExtent : packoffset(c4.z);
    float2 _77_uSurfaceTexel : packoffset(c5);
    float2 _77_uBlendSource : packoffset(c5.z);
    float2 _77_uBlendDest : packoffset(c6);
    float _77_uAref : packoffset(c6.z);
    float _77_uFix : packoffset(c6.w);
    int _77_uTextureMode : packoffset(c7);
    int _77_uLinear : packoffset(c7.y);
    int _77_uTfx : packoffset(c7.z);
    int _77_uTcc : packoffset(c7.w);
    int _77_uTexAlphaFixed : packoffset(c8);
    int _77_uShuffle : packoffset(c8.y);
    int _77_uAem : packoffset(c8.z);
    int _77_uFog : packoffset(c8.w);
    int _77_uAlphaTest : packoffset(c9);
    int _77_uAtst : packoffset(c9.y);
    int _77_uOutput : packoffset(c9.z);
    int _77_uBlendAlpha : packoffset(c9.w);
    int _77_uPabe : packoffset(c10);
    int _77_uFba : packoffset(c10.y);
    int _77_uAlphaSplit : packoffset(c10.z);
    int _77_uDate : packoffset(c10.w);
    int _77_uFrameBlend : packoffset(c11);
};

Texture2D<float4> uTexture : register(t1);
SamplerState _uTexture_sampler : register(s1);
Texture2D<float4> uFrame : register(t2);
SamplerState _uFrame_sampler : register(s2);

static float4 gl_FragCoord;
static float4 vColour;
static float3 vTexture;
static float vFog;
static float4 oColour;
static float4 oFactor;

struct SPIRV_Cross_Input
{
    noperspective float3 vTexture : TEXCOORD0;
    noperspective float4 vColour : TEXCOORD1;
    noperspective float vFog : TEXCOORD2;
    float4 gl_FragCoord : SV_Position;
};

struct SPIRV_Cross_Output
{
    float4 oColour : SV_Target0;
    float4 oFactor : SV_Target1;
};

float mod(float x, float y)
{
    return x - y * floor(x / y);
}

float2 mod(float2 x, float2 y)
{
    return x - y * floor(x / y);
}

float3 mod(float3 x, float3 y)
{
    return x - y * floor(x / y);
}

float4 mod(float4 x, float4 y)
{
    return x - y * floor(x / y);
}

int wrapTexel(int c, int mode, int size, int low, int high)
{
    if (mode == 0)
    {
        return c & (size - 1);
    }
    if (mode == 1)
    {
        return clamp(c, 0, size - 1);
    }
    if (mode == 2)
    {
        return clamp(c, low, high);
    }
    return (c & low) | high;
}

float4 texelAt(inout int2 c)
{
    int param = c.x;
    int param_1 = _77_uWrap.x;
    int param_2 = _77_uTexSize.x;
    int param_3 = _77_uRegion.x;
    int param_4 = _77_uRegion.y;
    int param_5 = c.y;
    int param_6 = _77_uWrap.y;
    int param_7 = _77_uTexSize.y;
    int param_8 = _77_uRegion.z;
    int param_9 = _77_uRegion.w;
    c = int2(wrapTexel(param, param_1, param_2, param_3, param_4), wrapTexel(param_5, param_6, param_7, param_8, param_9));
    c -= _77_uTexOrigin;
    if (_77_uWrap.x == 0)
    {
        c.x &= (_77_uTexSize.x - 1);
    }
    if (_77_uWrap.y == 0)
    {
        c.y &= (_77_uTexSize.y - 1);
    }
    c = clamp(c, int2(0, 0), _77_uTexExtent - int2(1, 1));
    return floor((uTexture.Load(int3(c, 0)) * 255.0f) + 0.5f.xxxx);
}

float surfaceCoordinate(inout float c, int mode, float size, float low, float high, float limit)
{
    float edge = (_77_uLinear != 0) ? 0.5f : 0.001000000047497451305389404296875f;
    if (mode == 1)
    {
        c = clamp(c, edge, size - edge);
    }
    else
    {
        if (mode == 2)
        {
            c = clamp(c, low + edge, (high + 1.0f) - edge);
        }
        else
        {
            c = mod(c, size);
        }
    }
    if (limit > 0.0f)
    {
        c = min(c, limit - edge);
    }
    return c;
}

void frag_main()
{
    float4 vertex = floor((vColour * 255.0f) + 0.0199999995529651641845703125f.xxxx);
    float3 rgb = vertex.xyz;
    float a = vertex.w;
    if (_77_uTextureMode != 0)
    {
        float2 uv = vTexture.xy / vTexture.z.xx;
        float4 t;
        if (_77_uTextureMode == 1)
        {
            if (_77_uLinear != 0)
            {
                float2 st = uv - 0.5f.xx;
                float2 first = floor(st);
                float2 f = floor(((st - first) * 256.0f) + 0.5f.xx) / 256.0f.xx;
                int2 i = int2(first);
                int2 param = i;
                float4 _291 = texelAt(param);
                int2 param_1 = i + int2(1, 0);
                float4 _296 = texelAt(param_1);
                float4 upper = floor(lerp(_291, _296, f.x.xxxx) + 0.5f.xxxx);
                int2 param_2 = i + int2(0, 1);
                float4 _309 = texelAt(param_2);
                int2 param_3 = i + int2(1, 1);
                float4 _313 = texelAt(param_3);
                float4 lower = floor(lerp(_309, _313, f.x.xxxx) + 0.5f.xxxx);
                t = floor(lerp(upper, lower, f.y.xxxx) + 0.5f.xxxx);
            }
            else
            {
                int2 param_4 = int2(uv);
                float4 _335 = texelAt(param_4);
                t = _335;
            }
        }
        else
        {
            float param_5 = uv.x;
            int param_6 = _77_uWrap.x;
            float param_7 = float(_77_uTexSize.x);
            float param_8 = float(_77_uRegion.x);
            float param_9 = float(_77_uRegion.y);
            float param_10 = float(_77_uTexExtent.x);
            float _359 = surfaceCoordinate(param_5, param_6, param_7, param_8, param_9, param_10);
            float param_11 = uv.y;
            int param_12 = _77_uWrap.y;
            float param_13 = float(_77_uTexSize.y);
            float param_14 = float(_77_uRegion.z);
            float param_15 = float(_77_uRegion.w);
            float param_16 = float(_77_uTexExtent.y);
            float _382 = surfaceCoordinate(param_11, param_12, param_13, param_14, param_15, param_16);
            uv = float2(_359, _382);
            t = floor((uTexture.SampleLevel(_uTexture_sampler, (uv + float2(_77_uTexOrigin)) * _77_uSurfaceTexel, 0.0f) * 255.0f) + 0.5f.xxxx);
        }
        if (_77_uTexAlphaFixed != 0)
        {
            bool _409 = _77_uAem != 0;
            bool _418;
            if (_409)
            {
                _418 = all(bool3(t.xyz.x == 0.0f.xxx.x, t.xyz.y == 0.0f.xxx.y, t.xyz.z == 0.0f.xxx.z));
            }
            else
            {
                _418 = _409;
            }
            float _419;
            if (_418)
            {
                _419 = 0.0f;
            }
            else
            {
                _419 = _77_uTa0;
            }
            t.w = _419;
        }
        if (_77_uShuffle == 1)
        {
            t = t.xyxy;
        }
        else
        {
            if (_77_uShuffle == 2)
            {
                t = t.zwzw;
            }
        }
        float va = a;
        if (_77_uTfx == 0)
        {
            rgb = min(floor((t.xyz * rgb) / 128.0f.xxx), 255.0f.xxx);
            float _466;
            if (_77_uTcc != 0)
            {
                _466 = min(floor((t.w * va) / 128.0f), 255.0f);
            }
            else
            {
                _466 = va;
            }
            a = _466;
        }
        else
        {
            if (_77_uTfx == 1)
            {
                rgb = t.xyz;
                float _490;
                if (_77_uTcc != 0)
                {
                    _490 = t.w;
                }
                else
                {
                    _490 = va;
                }
                a = _490;
            }
            else
            {
                rgb = min(floor((t.xyz * rgb) / 128.0f.xxx) + va.xxx, 255.0f.xxx);
                float _514;
                if (_77_uTcc != 0)
                {
                    float _520;
                    if (_77_uTfx == 2)
                    {
                        _520 = min(t.w + va, 255.0f);
                    }
                    else
                    {
                        _520 = t.w;
                    }
                    _514 = _520;
                }
                else
                {
                    _514 = va;
                }
                a = _514;
            }
        }
    }
    if (_77_uFog != 0)
    {
        float f_1 = floor(vFog + 0.0199999995529651641845703125f);
        rgb = floor((rgb * f_1) / 256.0f.xxx) + floor((_77_uFogColour * (255.0f - f_1)) / 256.0f.xxx);
    }
    if (_77_uDate != 0)
    {
        bool set = uFrame.Load(int3(int2(gl_FragCoord.xy), 0)).w >= 0.5f;
        if (set != (_77_uDate == 2))
        {
            discard;
        }
    }
    if (_77_uAlphaTest != 0)
    {
        bool _599;
        if (_77_uAtst == 2)
        {
            _599 = a < _77_uAref;
        }
        else
        {
            bool _611;
            if (_77_uAtst == 3)
            {
                _611 = a <= _77_uAref;
            }
            else
            {
                bool _622;
                if (_77_uAtst == 4)
                {
                    _622 = a == _77_uAref;
                }
                else
                {
                    bool _633;
                    if (_77_uAtst == 5)
                    {
                        _633 = a >= _77_uAref;
                    }
                    else
                    {
                        bool _644;
                        if (_77_uAtst == 6)
                        {
                            _644 = a > _77_uAref;
                        }
                        else
                        {
                            _644 = a != _77_uAref;
                        }
                        _633 = _644;
                    }
                    _622 = _633;
                }
                _611 = _622;
            }
            _599 = _611;
        }
        bool _pass = _599;
        if (_pass != (_77_uAlphaTest == 1))
        {
            discard;
        }
    }
    if (!((_77_uPabe != 0) && (a < 128.0f)))
    {
        float4 there = uFrame.Load(int3(int2(gl_FragCoord.xy), 0));
        float3 held = floor((there.xyz * 255.0f) + 0.5f.xxx);
        float heldAlpha = floor((there.w * 255.0f) + 0.5f);
        int selA = (_77_uFrameBlend - 1) % 3;
        int selB = ((_77_uFrameBlend - 1) / 3) % 3;
        int selD = (_77_uFrameBlend - 1) / 9;
        float3 _720;
        if (selA == 0)
        {
            _720 = rgb;
        }
        else
        {
            bool3 _728 = (selA == 1).xxx;
            _720 = float3(_728.x ? held.x : 0.0f.xxx.x, _728.y ? held.y : 0.0f.xxx.y, _728.z ? held.z : 0.0f.xxx.z);
        }
        float3 termA = _720;
        float3 _734;
        if (selB == 0)
        {
            _734 = rgb;
        }
        else
        {
            bool3 _742 = (selB == 1).xxx;
            _734 = float3(_742.x ? held.x : 0.0f.xxx.x, _742.y ? held.y : 0.0f.xxx.y, _742.z ? held.z : 0.0f.xxx.z);
        }
        float3 termB = _734;
        float3 _748;
        if (selD == 0)
        {
            _748 = rgb;
        }
        else
        {
            bool3 _756 = (selD == 1).xxx;
            _748 = float3(_756.x ? held.x : 0.0f.xxx.x, _756.y ? held.y : 0.0f.xxx.y, _756.z ? held.z : 0.0f.xxx.z);
        }
        float3 termD = _748;
        rgb = clamp(floor(((termA - termB) * heldAlpha) / 128.0f.xxx) + termD, 0.0f.xxx, 255.0f.xxx);
    }
    float _777;
    if (_77_uBlendAlpha == 0)
    {
        _777 = a;
    }
    else
    {
        _777 = _77_uFix;
    }
    float alpha = _777 / 128.0f;
    bool _790 = _77_uAlphaSplit != 0;
    bool _799;
    if (_790)
    {
        _799 = (alpha > 1.0f) != (_77_uAlphaSplit == 2);
    }
    else
    {
        _799 = _790;
    }
    if (_799)
    {
        discard;
    }
    float source = max(_77_uBlendSource.x + (_77_uBlendSource.y * alpha), 0.0f);
    float dest = clamp(_77_uBlendDest.x + (_77_uBlendDest.y * alpha), 0.0f, 1.0f);
    if ((_77_uPabe != 0) && (a < 128.0f))
    {
        source = 1.0f;
        dest = 0.0f;
    }
    float _838;
    if ((_77_uFba != 0) && (a < 128.0f))
    {
        _838 = a + 128.0f;
    }
    else
    {
        _838 = a;
    }
    float stored = _838;
    if (_77_uOutput == 1)
    {
        oColour = float4(1.0f, 1.0f, 1.0f, stored / 255.0f);
    }
    else
    {
        oColour = float4((rgb * source) / 255.0f.xxx, stored / 255.0f);
    }
    oFactor = dest.xxxx;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    gl_FragCoord = stage_input.gl_FragCoord;
    gl_FragCoord.w = 1.0 / gl_FragCoord.w;
    vColour = stage_input.vColour;
    vTexture = stage_input.vTexture;
    vFog = stage_input.vFog;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.oColour = oColour;
    stage_output.oFactor = oFactor;
    return stage_output;
}
)HLSL";

static const char kFillVertexHlsl[] = R"HLSL(cbuffer FillUniforms : register(b0)
{
    float4 _32_uRect : packoffset(c0);
    float2 _32_uSize : packoffset(c1);
    float2 _32_uStep : packoffset(c1.z);
    float2 _32_uOrigin : packoffset(c2);
    float2 _32_uTexel : packoffset(c2.z);
    int _32_uMode : packoffset(c3);
};


static float4 gl_Position;
static int gl_VertexIndex;
static float2 vTexel;

struct SPIRV_Cross_Input
{
    uint gl_VertexIndex : SV_VertexID;
};

struct SPIRV_Cross_Output
{
    noperspective float2 vTexel : TEXCOORD0;
    float4 gl_Position : SV_Position;
};

void vert_main()
{
    float2 corner = float2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    gl_Position = float4(lerp(_32_uRect.xy, _32_uRect.zw, corner), 0.0f, 1.0f);
    vTexel = corner * _32_uSize;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    gl_VertexIndex = int(stage_input.gl_VertexIndex);
    vert_main();
    SPIRV_Cross_Output stage_output;
    stage_output.gl_Position = gl_Position;
    stage_output.vTexel = vTexel;
    return stage_output;
}
)HLSL";

static const char kFillFragmentHlsl[] = R"HLSL(cbuffer FillUniforms : register(b0)
{
    float4 _14_uRect : packoffset(c0);
    float2 _14_uSize : packoffset(c1);
    float2 _14_uStep : packoffset(c1.z);
    float2 _14_uOrigin : packoffset(c2);
    float2 _14_uTexel : packoffset(c2.z);
    int _14_uMode : packoffset(c3);
};

Texture2D<float4> uSource : register(t1);
SamplerState _uSource_sampler : register(s1);

static float gl_FragDepth;
static float2 vTexel;
static float4 oColour;

struct SPIRV_Cross_Input
{
    noperspective float2 vTexel : TEXCOORD0;
};

struct SPIRV_Cross_Output
{
    float4 oColour : SV_Target0;
    float gl_FragDepth : SV_Depth;
};

void frag_main()
{
    float4 _22;
    if (_14_uMode == 2)
    {
        _22 = uSource.SampleLevel(_uSource_sampler, ((vTexel * _14_uStep) + _14_uOrigin) * _14_uTexel, 0.0f);
    }
    else
    {
        _22 = uSource.Load(int3(int2((floor(vTexel) * _14_uStep) + _14_uOrigin), 0));
    }
    float4 t = _22;
    oColour = t;
    float _73;
    if (_14_uMode == 1)
    {
        _73 = t.x;
    }
    else
    {
        _73 = 0.0f;
    }
    gl_FragDepth = _73;
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    vTexel = stage_input.vTexel;
    frag_main();
    SPIRV_Cross_Output stage_output;
    stage_output.gl_FragDepth = gl_FragDepth;
    stage_output.oColour = oColour;
    return stage_output;
}
)HLSL";
