#pragma once

#include "video.h"

#include <xr/xr.h>

// VR support in the renderer: which camera each of the game's draws is made
// with, and the per-eye camera patch.
//
// Stereo: video.cpp records each frame's commands as the render thread runs
// them, which draws the left eye, then runs them again for the right eye from
// the state the frame began in. The draws through the game's main cameras get
// the eye's view and field of view (VROnDraw, VRPatchVertexConstants).
//
// The game marks its camera passes in the render queue (video_vr.cpp hooks the
// world's draw job and the camera's apply function, on the guest thread that
// renders, so the markers stay in order with the draws). Everything else here
// runs on the render thread. video.cpp, guest_shader.cpp and resources.cpp
// only call into this file.

// Reads the constant table of a shader the game creates (guest_shader.cpp)
// into its VRShaderInfo (video.h), once per shader. With [VR] VRDiagnostics,
// also lists it in vr_shader_constants.txt in the user folder.
void VRParseShaderConstants(GuestShader* shader, const be<uint32_t>* function, uint64_t hash);

// Names a surface or texture after the render script buffer it is created for
// (g_surfaceCreationName), for the logs.
void VRTagResource(GuestBaseTexture* texture, const char* name);

// The first player's position (guest thread), for the logs: its distance
// from the main camera gives the game's units.
void VRNotePlayerPosition(float x, float y, float z);

// Render thread: frame boundaries (BeginCommandList, ExecuteCommandList).
// stereo: the frame is recorded to be drawn again for the right eye, so it is
// drawn for the left eye (unless split screen holds it flat).
void VRBeginRenderFrame(bool stereo);
void VREndRenderFrame();

// Render thread, at the frame's end: the frame was drawn for the left eye
// (some draws were patched with the headset's views), so the right eye's
// replay follows. views: the poses the eyes are drawn with.
bool VRIsStereoFrame(VRViews& views);

// Render thread: around the right eye's replay of the frame.
void VRBeginReplay();
void VREndReplay();

// Render thread: the markers (RenderCommands::VRSetCamera, VRBeginPass, VREndPass).
void VRProcSetCamera(uint32_t slot);
void VRProcBeginPass(uint32_t cameraIndex, uint32_t modeFlags, uint32_t passFlags);
void VRProcEndPass();

// Render thread: draws are looked at this frame (VR active, [VR] VRDiagnostics
// or [VR] VRDebugEyeOffset).
bool VRIsAnalysingDraws();

struct VRDrawState
{
    GuestShader* vertexShader;
    GuestShader* pixelShader;
    GuestSurface* renderTarget;
    GuestSurface* depthStencil;

    // The game's vertex shader constants, in guest byte order (256 float4).
    const uint32_t* vertexShaderConstants;
};

// Render thread: every draw, before its state is flushed, while
// VRIsAnalysingDraws. True when its vertex constants must be uploaded patched
// (VRPatchVertexConstants on a copy).
bool VROnDraw(const VRDrawState& state);

// Applies the current draw's patch to a copy of the vertex constants (guest byte order).
void VRPatchVertexConstants(uint32_t* constants);
