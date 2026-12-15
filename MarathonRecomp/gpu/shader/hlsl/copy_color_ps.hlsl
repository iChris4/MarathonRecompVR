#include "copy_common.hlsli"
#include "vr_stereo.hlsli"

VR_TEXTURE_2D(float4) g_Texture2DDescriptorHeap[] : register(t0, space0);

float4 shaderMain(in float4 position : SV_Position VR_PS_EYE_INPUTS) : SV_Target
{
    VR_TEXTURE_2D(float4) texture = g_Texture2DDescriptorHeap[g_PushConstants.ResourceDescriptorIndex];
    return texture.Load(VR_LOAD_COORD(int2(position.xy), VR_SOURCE_LAYER(texture)));
}
