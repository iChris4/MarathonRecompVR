#include "../../../../tools/XenosRecomp/XenosRecomp/shader_common.h"
#include "vr_stereo.hlsli"

// VR: scales a texture into a destination rectangle (in pixels), black outside
// it. Mirrors the headset's picture into the desktop window.
//
// In immersive frames the texture is the left eye's picture, and the HUD panel
// is laid over it where that eye sees it: each pixel's ray through the eye
// (g_EyeTangents: the view's tangents at the picture's left and top edges, and
// their spans) meets the panel's plane (its centre and half axes in the eye's
// space, in metres). The HUD texture (premultiplied by its coverage, in the
// game's gamma) is blended as the game would blend it over the picture before
// its gamma correction, which the picture holds already.

#ifdef __spirv__

#define g_TextureDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 0)
#define g_HudDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 4)
#define g_Gamma vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + 8)
#define g_HudEnabled vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 12)
#define g_DestinationRect vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 16)
#define g_EyeTangents vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 32)
#define g_HudCenter vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 48)
#define g_HudRight vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 64)
#define g_HudUp vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 80)
#define g_HudSize vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 96)

#else

cbuffer SharedConstants : register(b2, space4)
{
    uint g_TextureDescriptorIndex : packoffset(c0.x);
    uint g_HudDescriptorIndex : packoffset(c0.y);
    float g_Gamma : packoffset(c0.z);
    uint g_HudEnabled : packoffset(c0.w);
    float4 g_DestinationRect : packoffset(c1);
    float4 g_EyeTangents : packoffset(c2);
    float4 g_HudCenter : packoffset(c3);
    float4 g_HudRight : packoffset(c4);
    float4 g_HudUp : packoffset(c5);
    float2 g_HudSize : packoffset(c6);
};

#endif

// The most HUD texture samples per axis in a window pixel: the panel shrinks
// into the window, and its text would shimmer with one.
#define HUD_MAX_SAMPLES 4

float4 shaderMain(in float4 position : SV_Position VR_PS_EYE_INPUTS) : SV_Target
{
    float2 texCoord = (position.xy - g_DestinationRect.xy) / g_DestinationRect.zw;

    // Where the pixel's ray meets the panel's plane, as a HUD texture
    // coordinate: worked out for every pixel, so that its derivatives are.
    float3 hudCenter = g_HudCenter.xyz;
    float3 hudRight = g_HudRight.xyz;
    float3 hudUp = g_HudUp.xyz;
    float3 direction = float3(g_EyeTangents.xy + texCoord * g_EyeTangents.zw, -1.0);
    float3 normal = cross(hudRight, hudUp);
    float denominator = dot(direction, normal);
    float rayDistance = dot(hudCenter, normal) / (abs(denominator) > 1e-6 ? denominator : 1e-6);
    float3 offset = direction * rayDistance - hudCenter;
    float2 hudCoord = float2(dot(offset, hudRight) / max(dot(hudRight, hudRight), 1e-12), dot(offset, hudUp) / max(dot(hudUp, hudUp), 1e-12));
    hudCoord = float2(0.5 + 0.5 * hudCoord.x, 0.5 - 0.5 * hudCoord.y);
    float2 hudFootprint = max(abs(ddx(hudCoord)), abs(ddy(hudCoord)));

    if (any(texCoord < 0.0) || any(texCoord > 1.0))
        return float4(0.0, 0.0, 0.0, 1.0);

    VR_TEXTURE_2D(float4) texture = g_Texture2DDescriptorHeap[g_TextureDescriptorIndex];
    float3 color = texture.SampleLevel(g_SamplerDescriptorHeap[0], VR_SAMPLE_COORD(texCoord, VR_PS_EYE), 0).rgb;

    if (g_HudEnabled != 0 && rayDistance > 0.0 && all(hudCoord >= 0.0) && all(hudCoord <= 1.0))
    {
        // A box filter over the pixel's footprint on the HUD texture, of
        // bilinear samples two texels apart.
        VR_TEXTURE_2D(float4) hudTexture = g_Texture2DDescriptorHeap[g_HudDescriptorIndex];
        uint2 sampleCount = uint2(clamp(ceil(hudFootprint * g_HudSize * 0.5), 1.0, float(HUD_MAX_SAMPLES)));
        float2 halfTexel = 0.5 / g_HudSize;
        float4 hud = 0.0;

        [loop]
        for (uint y = 0; y < sampleCount.y; y++)
        {
            [loop]
            for (uint x = 0; x < sampleCount.x; x++)
            {
                float2 sampleOffset = (float2(x, y) + 0.5) / float2(sampleCount) - 0.5;
                float2 sampleCoord = clamp(hudCoord + sampleOffset * hudFootprint, halfTexel, 1.0 - halfTexel);
                hud += hudTexture.SampleLevel(g_SamplerDescriptorHeap[0], VR_SAMPLE_COORD(sampleCoord, 0), 0);
            }
        }

        hud /= float(sampleCount.x * sampleCount.y);

        float3 background = pow(color, 1.0 / g_Gamma);
        color = pow(saturate(background * (1.0 - hud.a) + hud.rgb), g_Gamma);
    }

    return float4(color, 1.0);
}
