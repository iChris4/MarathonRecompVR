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

// Guest threads: a game frame begins (Sonicteam::DocMarathonState::Update,
// paused or not), and the game updates a cutscene this frame
// (Sonicteam::EventEntityTask::Update), draws a movie
// (Sonicteam::MovieObjectWmv::Draw) or updates the main menu
// (Sonicteam::MainMenuTask::Update). While one plays, frames that draw the
// world go on the floating screen, as the game frames them: always for movies
// and the main menu (its characters stand in front of a 2D background drawn
// into the world's picture), and for cutscenes with [VR] VRCutsceneScreen
// (their cuts and camera moves are hard to watch around the head).
void VRBeginGameFrame(bool paused);
void VRNoteCutscene();
void VRNoteMovie();
void VRNoteMainMenu();

// Render thread: frame boundaries (BeginCommandList, ExecuteCommandList).
// stereo: the frame is drawn per eye for the headset (unless split screen, a
// cutscene or a movie keeps it flat): for the left eye, then again from its
// recording for the right eye, or for both eyes at once (singlePass).
// hudPanel: the frame's HUD may be drawn apart, into the HUD panel's texture
// (see VRDrawRoute). singlePass: single-pass stereo draws both eyes at once, in
// the headset or for [VR] VRDebugSinglePass's desktop test.
void VRBeginRenderFrame(bool stereo, bool hudPanel, bool singlePass);
void VREndRenderFrame();

// Render thread, at the frame's end: the frame was drawn for the left eye
// (some draws were patched with the headset's views), so the right eye's
// replay follows. views: the poses the eyes are drawn with.
bool VRIsStereoFrame(VRViews& views);

// Render thread: around the right eye's replay of the frame.
void VRBeginReplay();
void VREndReplay();

// Render thread, single-pass stereo: the frame went to the headset per eye.
void VRNoteImmersiveFrame();

// Render thread: the markers (RenderCommands::VRSetCamera, VRBeginPass, VREndPass).
// The frame's first world pass says whether a cutscene, a movie or the main
// menu plays.
void VRProcSetCamera(uint32_t slot);
void VRProcBeginPass(uint32_t cameraIndex, uint32_t modeFlags, uint32_t passFlags, bool cutscene, bool movie, bool mainMenu);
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

    // The draw writes colour into the back buffer.
    bool intoBackBuffer;

    // The game's vertex shader constants, in guest byte order (256 float4).
    const uint32_t* vertexShaderConstants;

    // DrawPrimitiveUP: the game's vertices (guest byte order), else null.
    const uint8_t* vertices;
    uint32_t vertexStride;
    uint32_t vertexCount;

    // The textures bound (16), for the logs.
    GuestTexture* const* textures;
};

// The HUD panel. In frames drawn per eye, once the world has been drawn, the
// game's 2D drawn into the back buffer (the csd, font, gindows and
// MaskCopyFilter shaders) and
// ImGui are drawn once, into a texture of their own, which the headset shows on
// a panel in front of the game camera. Fades covering the whole screen stay
// over the whole view, in each eye.
enum class VRDrawRoute
{
    // Drawn as the game made it (with the eye's patch, if any).
    Draw,

    // Drawn into the HUD texture instead (the left eye's pass).
    Hud,

    // Drawn as the game made it, and what it leaves of what is under it is
    // applied to the HUD drawn so far (the left eye's pass): a fade, or
    // anything else drawn into the back buffer over the HUD.
    DrawAndHud,

    // Not drawn: a HUD draw in the right eye's replay.
    Skip
};

struct VRDrawDecision
{
    // Each eye the draw reaches: the eye of the pass being drawn (frame
    // replay), or in single-pass stereo the left eye, then the right.
    struct Eye
    {
        // The vertex constants must be uploaded patched (VRPatchVertexConstants
        // on a copy), and the clip plane (VRPatchClipPlane), if enabled.
        bool patch = false;

        // Not drawn for this eye: the lens flare's elements but its glow, and
        // the glow while the sun is outside the eye's view.
        bool skip = false;

        // DrawPrimitiveUP: the first two floats of each vertex become
        // (x * m[0] + y * m[1] + m[2], x * m[3] + y * m[4] + m[5]) for this eye.
        // The quads placed on the screen around a point of the world (the
        // enemies' gauges, the icons over people's heads) are offset from it in
        // screen axes: they turn with the eye and keep the size the game's field
        // of view gives them. The sun's glow is shaped as the sky around the sun
        // looks from the eye instead.
        bool transformVertices = false;
        float vertexTransform[6]{};
    };

    Eye eyes[2];

    // Single-pass stereo: the eyes differ in their vertices or in whether they
    // are drawn, so the draw is made once per eye.
    bool eachEye = false;

    VRDrawRoute route = VRDrawRoute::Draw;
};

// Single-pass stereo: how a draw reaches the eyes.
enum class VRStereoDraw
{
    // Once, for the left eye, into layer 0: targets with one layer.
    LeftEye,

    // Once with two instances, odd ones drawing the right eye.
    BothEyes,

    // Once per eye (VRDrawDecision::eachEye).
    EachEye
};

// Render thread, [VR] VRDiagnostics: a draw of a single-pass stereo frame, and
// whether its render target and depth surface have different layer counts.
void VRNoteStereoDraw(VRStereoDraw draw, bool layerMismatch);

// Render thread: every draw, before its state is flushed, while VRIsAnalysingDraws.
VRDrawDecision VROnDraw(const VRDrawState& state);

// Render thread: ImGui is drawn (Draw, Hud or Skip).
VRDrawRoute VROnImGui();

// Render thread, for [VR] VRDiagnostics: the game copies a surface into a
// texture (StretchRect), and a resource is destroyed. The log lists the
// textures a frame reads before it copies into them, which hold an earlier
// frame's picture (and in the right eye's replay, the left eye's), and the
// copies single-pass stereo's layers would get wrong (GetVRLayerCount).
void VROnTextureCopy(const GuestBaseTexture* texture, const GuestSurface* source);
void VRForgetResource(const void* resource);

// Single-pass stereo: the layers a render target, a depth surface or a texture
// the game copies surfaces into gets, one per eye or one for both eyes. Its
// type, size, name (VRTagResource) and vrTarget must be set. [VR]
// VRDiagnostics checks the rule on the game's draws and copies (the 5 s log's
// "layers" lines).
uint32_t GetVRLayerCount(const GuestBaseTexture* texture);

// The game thread, at the end of each Video::Present with [VR] VRDiagnostics:
// the frame's timings in milliseconds, for the 5 s log. They are the baseline
// single-pass stereo is measured against.
struct VRFrameTimings
{
    // The game thread: between its presents, and its waits for the headset
    // (xrWaitFrame, in VR::BeginFrame), for the render thread to submit the
    // frame, and for the GPU to finish an older frame.
    double gameFrame = 0.0;
    double headsetWait = 0.0;
    double renderThreadWait = 0.0;
    double gpuWait = 0.0;

    // The render thread: from the frame's start to its submission, the time it
    // spent processing commands (not waiting for them), and of that the right
    // eye's replay and the uploads of vertex and pixel shader constants (with
    // their camera patches), with the kilobytes they wrote.
    double renderSpan = 0.0;
    double renderBusy = 0.0;
    double replay = 0.0;
    double constantUploads = 0.0;
    double constantKB = 0.0;

    // The GPU on a frame's command list (the last one measured).
    double gpu = 0.0;
};

void VRNoteFrameTimings(const VRFrameTimings& timings);

// Applies the current draw's patch for its eye (VRDrawDecision::eyes) to a copy
// of the vertex constants (guest byte order): the registers it rewrites are
// computed from the game's (original) and written into the copy (constants).
void VRPatchVertexConstants(const uint32_t* original, uint32_t* constants, uint32_t eye);

// Applies the current draw's patch for its eye to a copy of the clip plane (in
// clip space, so that the patched positions are clipped where the game's were).
void VRPatchClipPlane(float* plane, uint32_t eye);
