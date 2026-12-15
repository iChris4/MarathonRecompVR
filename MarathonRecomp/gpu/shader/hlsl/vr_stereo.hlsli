#pragma once

// VR single-pass stereo: the host shaders' VR_STEREO variants, used while every
// shader draws both eyes at once (see shader_common.h). Every 2D view is then an
// array view. The vertex shader picks the eye, the render target layer and the
// viewport, and passes them right after the position. On D3D12 the pixel shader
// declares all three there too, so that both stages pack their interpolators
// into the same registers; on Vulkan it cannot read the layer, and the
// interpolators match by location.
//
// Without VR_STEREO every macro leaves the shader as it was.

#ifdef VR_STEREO

#define VR_TEXTURE_2D(TYPE) Texture2DArray<TYPE>
#define VR_TEXTURE_2D_MS(TYPE, COUNT) Texture2DMSArray<TYPE, COUNT>

#define VR_SAMPLE_COORD(texCoord, layer) float3(texCoord, layer)
#define VR_LOAD_COORD(position, layer) int4(position, layer, 0)
#define VR_LOAD_MS_COORD(position, layer) int3(position, layer)
#define VR_GET_DIMENSIONS(texture, width, height) { uint vrLayerCount; texture.GetDimensions(width, height, vrLayerCount); }

// Parameter list pieces, each starting with a comma: after the vertex shader's
// last input, and after the position output or input.
#define VR_VS_INSTANCE_INPUT , in uint iStereoInstanceId : SV_InstanceID
#define VR_VS_EYE_OUTPUTS , out nointerpolation uint oEye : EYE, out nointerpolation uint oLayer : SV_RenderTargetArrayIndex, out nointerpolation uint oViewport : SV_ViewportArrayIndex

#ifdef __spirv__
#define VR_PS_EYE_INPUTS , in nointerpolation uint iEye : EYE
#else
#define VR_PS_EYE_INPUTS , in nointerpolation uint iEye : EYE, in nointerpolation uint iLayer : SV_RenderTargetArrayIndex, in nointerpolation uint iViewport : SV_ViewportArrayIndex
#endif

#define VR_PS_EYE iEye

// The layer of a source an eye reads: its own, or the last of a source with
// fewer (a copy of a one-layer source into both layers of its target). Loads
// do not clamp the layer as samplers do.
template<typename T> uint VRSourceLayer(T texture, uint eye)
{
    uint width, height, layerCount;
    texture.GetDimensions(width, height, layerCount);
    return min(eye, layerCount - 1);
}

template<typename T> uint VRSourceLayerMS(T texture, uint eye)
{
    uint width, height, layerCount, sampleCount;
    texture.GetDimensions(width, height, layerCount, sampleCount);
    return min(eye, layerCount - 1);
}

#define VR_SOURCE_LAYER(texture) VRSourceLayer(texture, VR_PS_EYE)
#define VR_SOURCE_LAYER_MS(texture) VRSourceLayerMS(texture, VR_PS_EYE)

// Draws the host issues itself: two instances draw both eyes into a two-layer
// target, one instance the left eye into layer 0.
#define VR_HOST_VS_EYE() oEye = iStereoInstanceId & 1; oLayer = oEye; oViewport = oEye

// The same for interpolator structures shared by both stages: the eye after
// the position, and on D3D12 the layer and viewport. Vulkan's vertex shader
// writes those as separate outputs (VR_VS_SPIRV_LAYER_OUTPUTS after the
// structure).
#ifdef __spirv__
#define VR_INTERPOLATORS nointerpolation uint Eye : EYE;
#define VR_VS_SPIRV_LAYER_OUTPUTS , out nointerpolation uint oLayer : SV_RenderTargetArrayIndex, out nointerpolation uint oViewport : SV_ViewportArrayIndex
#define VR_VS_SET_LAYER(interpolators, layer, viewport) oLayer = (layer); oViewport = (viewport)
#else
#define VR_INTERPOLATORS nointerpolation uint Eye : EYE; nointerpolation uint Layer : SV_RenderTargetArrayIndex; nointerpolation uint Viewport : SV_ViewportArrayIndex;
#define VR_VS_SPIRV_LAYER_OUTPUTS
#define VR_VS_SET_LAYER(interpolators, layer, viewport) interpolators.Layer = (layer); interpolators.Viewport = (viewport)
#endif

#define VR_HOST_VS_EYE_STRUCT(interpolators) interpolators.Eye = iStereoInstanceId & 1; VR_VS_SET_LAYER(interpolators, interpolators.Eye, interpolators.Eye)
#define VR_PS_EYE_STRUCT(interpolators) (interpolators).Eye

#else

#define VR_TEXTURE_2D(TYPE) Texture2D<TYPE>
#define VR_TEXTURE_2D_MS(TYPE, COUNT) Texture2DMS<TYPE, COUNT>

#define VR_SAMPLE_COORD(texCoord, layer) (texCoord)
#define VR_LOAD_COORD(position, layer) int3(position, 0)
#define VR_LOAD_MS_COORD(position, layer) int2(position)
#define VR_GET_DIMENSIONS(texture, width, height) texture.GetDimensions(width, height)

#define VR_VS_INSTANCE_INPUT
#define VR_VS_EYE_OUTPUTS
#define VR_PS_EYE_INPUTS
#define VR_PS_EYE 0

#define VR_SOURCE_LAYER(texture) 0
#define VR_SOURCE_LAYER_MS(texture) 0

#define VR_HOST_VS_EYE()

#define VR_INTERPOLATORS
#define VR_VS_SPIRV_LAYER_OUTPUTS
#define VR_HOST_VS_EYE_STRUCT(interpolators)
#define VR_PS_EYE_STRUCT(interpolators) 0

#endif
