#include "../../../../tools/XenosRecomp/XenosRecomp/shader_common.h"
#include "vr_stereo.hlsli"

// VR: the HUD panel's texture (the game's 2D and ImGui, premultiplied by their
// coverage, in the game's gamma) stretched over a headset image. Its colours
// are gamma-corrected like the eyes' and premultiplied again in linear light,
// which is how the compositor blends the panel over the eyes (the image is
// read as sRGB).

#ifdef __spirv__

#define g_Gamma vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + 0)
#define g_TextureDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 4)
#define g_InverseOutputSize vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 8)

#else

cbuffer SharedConstants : register(b2, space4)
{
    float g_Gamma;
    uint g_TextureDescriptorIndex;
    float2 g_InverseOutputSize;
};

#endif

float SrgbToLinear(float value)
{
    return value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4);
}

float LinearToSrgb(float value)
{
    return value <= 0.0031308 ? value * 12.92 : 1.055 * pow(value, 1.0 / 2.4) - 0.055;
}

float4 shaderMain(in float4 position : SV_Position VR_PS_EYE_INPUTS) : SV_Target
{
    VR_TEXTURE_2D(float4) texture = g_Texture2DDescriptorHeap[g_TextureDescriptorIndex];

    float4 color = texture.SampleLevel(g_SamplerDescriptorHeap[0], VR_SAMPLE_COORD(position.xy * g_InverseOutputSize, VR_PS_EYE), 0);
    if (color.a <= 1.0 / 512.0)
        return 0.0;

    float3 encoded = pow(saturate(color.rgb / color.a), g_Gamma);

    return float4(
        LinearToSrgb(SrgbToLinear(encoded.r) * color.a),
        LinearToSrgb(SrgbToLinear(encoded.g) * color.a),
        LinearToSrgb(SrgbToLinear(encoded.b) * color.a),
        color.a);
}
