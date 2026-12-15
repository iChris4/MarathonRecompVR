#include "../../../../tools/XenosRecomp/XenosRecomp/shader_common.h"
#include "vr_stereo.hlsli"

#ifndef __spirv__

cbuffer SharedConstants : register(b2, space4)
{
	DEFINE_SHARED_CONSTANTS();
};

#endif

// In single-pass stereo each eye counts into its own slot.
[earlydepthstencil]
float4 shaderMain(in float4 position : SV_Position VR_PS_EYE_INPUTS) : SV_Target
{
    atomicFetchAddUint(g_ConditionalSurveyBuffer, g_conditionalSurveyIndex + VR_PS_EYE * VR_STEREO_SURVEY_STRIDE, 1);
    return float4(0.0, 0.0, 0.0, 0.0);
}
