#include "video_vr.h"
#include "render_command.h"

#include <kernel/function.h>
#include <kernel/memory.h>
#include <os/logger.h>
#include <shader/shader_cache.h>
#include <stdx/string.h>
#include <user/config.h>
#include <user/paths.h>
#include <xr/xr.h>
#include <xr/xr_math.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ---------------------------------------------------------------------------
// Matrices
// ---------------------------------------------------------------------------

// A 4x4 matrix of row vectors (a point p maps to p * M), as the game stores
// its matrices, in double precision.
struct VRMatrix
{
    double m[4][4]{};
};

static VRMatrix VRMatrixIdentity()
{
    VRMatrix result;

    for (int i = 0; i < 4; i++)
        result.m[i][i] = 1.0;

    return result;
}

static VRMatrix VRMatrixFromFloats(const float* values)
{
    VRMatrix result;

    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
            result.m[i][j] = values[i * 4 + j];
    }

    return result;
}

static VRMatrix VRMatrixTranspose(const VRMatrix& matrix)
{
    VRMatrix result;

    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
            result.m[i][j] = matrix.m[j][i];
    }

    return result;
}

static VRMatrix VRMatrixMultiply(const VRMatrix& a, const VRMatrix& b)
{
    VRMatrix result;

    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            double sum = 0.0;

            for (int k = 0; k < 4; k++)
                sum += a.m[i][k] * b.m[k][j];

            result.m[i][j] = sum;
        }
    }

    return result;
}

// Gauss-Jordan elimination with partial pivoting. False when singular.
static bool VRMatrixInvert(const VRMatrix& matrix, VRMatrix& inverse)
{
    double a[4][8];

    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            a[i][j] = matrix.m[i][j];
            a[i][j + 4] = (i == j) ? 1.0 : 0.0;
        }
    }

    for (int column = 0; column < 4; column++)
    {
        int pivot = column;

        for (int row = column + 1; row < 4; row++)
        {
            if (std::abs(a[row][column]) > std::abs(a[pivot][column]))
                pivot = row;
        }

        if (std::abs(a[pivot][column]) < 1e-12)
            return false;

        if (pivot != column)
        {
            for (int j = 0; j < 8; j++)
                std::swap(a[pivot][j], a[column][j]);
        }

        double scale = 1.0 / a[column][column];

        for (int j = 0; j < 8; j++)
            a[column][j] *= scale;

        for (int row = 0; row < 4; row++)
        {
            if (row == column)
                continue;

            double factor = a[row][column];

            if (factor != 0.0)
            {
                for (int j = 0; j < 8; j++)
                    a[row][j] -= factor * a[column][j];
            }
        }
    }

    for (int i = 0; i < 4; i++)
    {
        for (int j = 0; j < 4; j++)
            inverse.m[i][j] = a[i][j + 4];
    }

    return true;
}

// The game's camera matrices in row-vector form. A perspective projection's
// w is exactly +-z: [2][3] for row vectors, [3][2] for column vectors (the
// other of the two is the depth offset, which is close to -1 with a near
// plane at 1, so the exact one decides).
static VRMatrix VRProjectionToRowVectors(const float* values)
{
    VRMatrix matrix = VRMatrixFromFloats(values);

    if (std::abs(std::abs(matrix.m[3][2]) - 1.0) < std::abs(std::abs(matrix.m[2][3]) - 1.0))
        matrix = VRMatrixTranspose(matrix);

    return matrix;
}

// An affine view has (0, 0, 0, 1) as its last column for row vectors, as its
// last row for column vectors.
static VRMatrix VRViewToRowVectors(const float* values)
{
    VRMatrix matrix = VRMatrixFromFloats(values);

    double lastRow = std::abs(matrix.m[3][0]) + std::abs(matrix.m[3][1]) + std::abs(matrix.m[3][2]);
    double lastColumn = std::abs(matrix.m[0][3]) + std::abs(matrix.m[1][3]) + std::abs(matrix.m[2][3]);

    if (lastRow < lastColumn)
        matrix = VRMatrixTranspose(matrix);

    return matrix;
}

// Shader constants are kept in guest byte order.
static float LoadConstant(const uint32_t* constant)
{
    uint32_t value = ByteSwap(*constant);
    float result;
    memcpy(&result, &value, sizeof(result));
    return result;
}

static void StoreConstant(uint32_t* constant, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    *constant = ByteSwap(bits);
}

// ---------------------------------------------------------------------------
// Shaders
// ---------------------------------------------------------------------------

static std::mutex g_vrShaderMutex;
static std::ofstream g_vrShaderDump;
static bool g_vrShaderDumpOpened;

void VRParseShaderConstants(GuestShader* shader, const be<uint32_t>* function, uint64_t hash)
{
    std::lock_guard lock(g_vrShaderMutex);

    if (shader->vr.parsed)
        return;

    VRShaderInfo info;
    info.parsed = true;

    const char* filename = shader->shaderCacheEntry != nullptr ? shader->shaderCacheEntry->filename : "";
    std::string_view file(filename);
    size_t slash = file.find_last_of('/');
    std::string_view baseName = (slash == std::string_view::npos) ? file : file.substr(slash + 1);
    // MaskCopyFilter: the HUD's pictures through a mask (HUDPopupScreen: the
    // radar map).
    info.twoD = baseName == "csd.fxo" || baseName == "csdBG.fxo" || baseName == "font.fxo" || baseName == "gindows.fxo" ||
        baseName == "MaskCopyFilter.fxo";
    info.lensFlare = baseName == "lensflare.fxo";
    info.balloonIcon = baseName == "balloonicon.fxo";
    info.csd3D = baseName == "csd3D.fxo";

    bool dumping = Config::VRDiagnostics;
    std::string dump;

    if (dumping)
        dump = fmt::format("{:016X} {} {}:", hash, shader->type == ResourceType::VertexShader ? "VS" : "PS", filename);

    // The Xenos shader container: the constant table's offset is at +0x10,
    // the container's size the sum of the words at +4 and +8.
    const uint8_t* container = reinterpret_cast<const uint8_t*>(function);
    uint32_t containerSize = function[1] + function[2];
    uint32_t constantTableOffset = function[4];

    if (constantTableOffset != 0 && constantTableOffset + 0x20 <= containerSize)
    {
        // ConstantTableContainer: a size, then the D3DXSHADER_CONSTANTTABLE its offsets are relative to.
        const uint8_t* table = container + constantTableOffset + 4;
        uint32_t tableSize = containerSize - constantTableOffset - 4;
        uint32_t constantCount = *reinterpret_cast<const be<uint32_t>*>(table + 12);
        uint32_t constantInfoOffset = *reinterpret_cast<const be<uint32_t>*>(table + 16);

        constexpr uint32_t ConstantInfoSize = 20;
        constexpr uint16_t RegisterSetFloat4 = 2;
        constexpr uint16_t RegisterSetSampler = 3;
        static constexpr char RegisterPrefixes[] = { 'b', 'i', 'c', 's' };

        // The float registers declared; all of them if the table ends early.
        uint64_t constantMask[4]{};
        bool complete = true;

        for (uint32_t i = 0; i < constantCount; i++)
        {
            uint32_t entryOffset = constantInfoOffset + i * ConstantInfoSize;
            if (entryOffset + ConstantInfoSize > tableSize)
            {
                complete = false;
                break;
            }

            const uint8_t* entry = table + entryOffset;
            uint32_t nameOffset = *reinterpret_cast<const be<uint32_t>*>(entry);
            uint16_t registerSet = *reinterpret_cast<const be<uint16_t>*>(entry + 4);
            uint16_t registerIndex = *reinterpret_cast<const be<uint16_t>*>(entry + 6);
            uint16_t registerCount = *reinterpret_cast<const be<uint16_t>*>(entry + 8);

            if (registerSet == RegisterSetFloat4)
            {
                for (uint32_t r = registerIndex; r < uint32_t(registerIndex) + std::max<uint32_t>(registerCount, 1) && r < 256; r++)
                    constantMask[r / 64] |= 1ull << (r % 64);
            }

            if (nameOffset >= tableSize)
                continue;

            std::string_view name(reinterpret_cast<const char*>(table + nameOffset), strnlen(reinterpret_cast<const char*>(table + nameOffset), tableSize - nameOffset));

            if (dumping)
                dump += fmt::format(" {} {}{}x{}", name, registerSet < std::size(RegisterPrefixes) ? RegisterPrefixes[registerSet] : '?', registerIndex, registerCount);

            if (registerSet == RegisterSetSampler)
            {
                info.sampled = true;

                for (uint32_t s = registerIndex; s < uint32_t(registerIndex) + std::max<uint32_t>(registerCount, 1) && s < 16; s++)
                    info.samplers |= uint16_t(1u << s);
            }

            if (registerSet != RegisterSetFloat4)
                continue;

            int16_t index = int16_t(registerIndex);

            if (name == "g_MatW")
                info.matW = index;
            else if (name == "g_MatWV")
                info.matWV = index;
            else if (name == "g_MatWVP")
                info.matWVP = index;
            else if (name == "g_MatV")
                info.matV = index;
            else if (name == "g_MatVI")
                info.matVI = index;
            else if (name == "g_MatP")
                info.matP = index;
            else if (name == "g_MatVP")
                info.matVP = index;
            else if (name == "g_mtxCSMViewProj")
                info.matShadow = index;
            else if (name == "g_mPrevView")
                info.prevView = index;
            else if (name == "g_ClipInfo")
                info.clipInfo = index;
            else if (name == "g_RTDimensions")
                info.rtDimensions = index;
        }

        if (complete)
            memcpy(info.constantMask, constantMask, sizeof(info.constantMask));
    }
    else if (dumping)
    {
        dump += " (no constant table)";
    }

    shader->vr = info;

    if (dumping)
    {
        if (!g_vrShaderDumpOpened)
        {
            g_vrShaderDumpOpened = true;
            g_vrShaderDump.open(GetUserPath() / "vr_shader_constants.txt", std::ios::out | std::ios::trunc);
        }

        if (g_vrShaderDump.is_open())
        {
            g_vrShaderDump << dump << '\n';
            g_vrShaderDump.flush();
        }
    }
}

void VRTagResource(GuestBaseTexture* texture, const char* name)
{
    if (texture == nullptr)
        return;

    texture->vrTarget = true;

    if (name == nullptr)
        return;

    strncpy(texture->vrName, name, sizeof(texture->vrName) - 1);
    texture->vrName[sizeof(texture->vrName) - 1] = '\0';
}

uint32_t GetVRLayerCount(const GuestBaseTexture* texture)
{
    // Textures the game only reads, and real texture arrays and volumes (the
    // shadow cascades are drawn into an array's slices), keep one layer.
    if (texture == nullptr || !texture->vrTarget || texture->type == ResourceType::ArrayTexture || texture->type == ResourceType::VolumeTexture)
        return 1;

    // Drawn once for both eyes: the shadow maps, the radar map and the
    // textures of the user passes, which are not drawn from the game camera.
    std::string_view name = texture->vrName;

    if (name.starts_with("csm") || name.starts_with("radermap") || name.starts_with("user"))
        return 1;

    // Square and tiny targets are not views of the screen (shadow maps,
    // environment maps, luminance).
    if (texture->width == texture->height || texture->width <= 64 || texture->height <= 64)
        return 1;

    return 2;
}

// ---------------------------------------------------------------------------
// Camera markers (the guest thread that renders)
// ---------------------------------------------------------------------------

// The camera types of the render scripts (SetCurrentCamera, RenderWorld), by
// the index the world's draw job holds (the name table in sub_8263FE60).
static const char* GetVRCameraTypeName(uint32_t index)
{
    static constexpr const char* Names[] =
    {
        "main", "mainxp", "mainsky", "mainpsi", "mainoc", "mainglare", "mainafterpp",
        "light0", "light1", "light2", "light3", "reflection0", "reflectionsky",
        "mainuser0", "mainuser1", "user0", "user1", "type17", "radermap"
    };

    return index < std::size(Names) ? Names[index] : "unknown";
}

// The camera types drawn from the player's eyes, which VR gives each eye.
static bool IsVRMainCameraType(uint32_t index)
{
    return index <= 6 || index == 13 || index == 14;
}

// The cameras the water's reflections are drawn from (render_reflection.lua),
// the main cameras mirrored, which VR mirrors each eye's for.
static bool IsVRReflectionCameraType(uint32_t index)
{
    return index == 11 || index == 12;
}

// The sky's cameras (mainsky, reflectionsky). The sky shaders centre the dome
// on the camera: it is meant to be infinitely far, without parallax.
static bool IsVRSkyCameraType(uint32_t index)
{
    return index == 2 || index == 12;
}

// A camera as it was applied, copied when the game applies it so that the
// render thread sees the values the draws that follow were made with.
struct VRCameraSnapshot
{
    uint32_t guestAddress = 0;
    char name[32]{};
    float view[16]{};
    float projection[16]{};
    uint32_t projectionType = 0; // 0 perspective, 1 orthographic.
    float fov = 0.0f;
    float aspectWidth = 0.0f;
    float aspectHeight = 0.0f;
    float nearZ = 0.0f;
    float farZ = 0.0f;
    bool clipPlaneEnabled = false;
    float clipPlane[4]{};
};

// Written by the guest thread, read by the render thread a frame later at
// most (Present waits for the render thread), so the ring never laps.
static constexpr uint32_t VR_CAMERA_RING_SIZE = 1024;
static VRCameraSnapshot g_vrCameraRing[VR_CAMERA_RING_SIZE];
static std::atomic<uint32_t> g_vrCameraRingNext;

static void ReadGuestMatrix(const uint8_t* address, float* values)
{
    for (int i = 0; i < 16; i++)
        values[i] = *reinterpret_cast<const be<float>*>(address + i * 4);
}

static void EnqueueVRCamera(uint8_t* base, uint32_t camera)
{
    uint32_t slot = g_vrCameraRingNext.fetch_add(1) % VR_CAMERA_RING_SIZE;
    VRCameraSnapshot& snapshot = g_vrCameraRing[slot];
    const uint8_t* pCamera = base + camera;

    // Sonicteam::SoX::Scenery::CameraImp: the name at +0x04, the lens at
    // +0x20 (field of view, aspect width and height, near, far), the view at
    // +0x50, the projection built from the lens at +0x90 (sub_82590A28), its
    // kind at +0x128, the clip plane flag at +0x1E0 and the plane at +0x1F0.
    snapshot.guestAddress = camera;

    const char* name = reinterpret_cast<const stdx::string*>(pCamera + 0x04)->c_str();
    strncpy(snapshot.name, name != nullptr ? name : "", sizeof(snapshot.name) - 1);
    snapshot.name[sizeof(snapshot.name) - 1] = '\0';

    snapshot.fov = *reinterpret_cast<const be<float>*>(pCamera + 0x20);
    snapshot.aspectWidth = *reinterpret_cast<const be<float>*>(pCamera + 0x24);
    snapshot.aspectHeight = *reinterpret_cast<const be<float>*>(pCamera + 0x28);
    snapshot.nearZ = *reinterpret_cast<const be<float>*>(pCamera + 0x2C);
    snapshot.farZ = *reinterpret_cast<const be<float>*>(pCamera + 0x30);
    ReadGuestMatrix(pCamera + 0x50, snapshot.view);
    ReadGuestMatrix(pCamera + 0x90, snapshot.projection);
    snapshot.projectionType = *reinterpret_cast<const be<uint32_t>*>(pCamera + 0x128);
    snapshot.clipPlaneEnabled = (*reinterpret_cast<const be<uint32_t>*>(pCamera + 0x1E0) & 1) != 0;

    for (int i = 0; i < 4; i++)
        snapshot.clipPlane[i] = *reinterpret_cast<const be<float>*>(pCamera + 0x1F0 + i * 4);

    g_renderQueue.enqueue(RenderCommands::VRSetCamera{ slot });
}

// Sonicteam::SoX::Scenery::CameraImp: applies the camera to the render state,
// its view (sub_8259AE78) and projection (sub_8259AE28), and its clip plane.
// Slot +0x38 of the vtable at 0x82046774, called by the camera's draw (slot
// +0x34, sub_82590628) and wherever else a pass draws through a camera.
PPC_FUNC_IMPL(__imp__sub_82590740);
PPC_FUNC(sub_82590740)
{
    EnqueueVRCamera(base, ctx.r3.u32);
    __imp__sub_82590740(ctx, base);
}

// Cutscenes, movies and the main menu: the game frames (DocMarathonState::Update,
// not counted while paused) in which the game last updated a cutscene, drew a
// movie or updated the main menu. One plays while it did in the last
// VR_SCENE_HOLD_FRAMES frames, so the frame the world is drawn in sees it
// whichever guest thread draws.
static constexpr uint64_t VR_SCENE_HOLD_FRAMES = 2;
static std::atomic<uint64_t> g_vrGameFrame{ VR_SCENE_HOLD_FRAMES + 1 };
static std::atomic<uint64_t> g_vrCutsceneGameFrame;
static std::atomic<uint64_t> g_vrMovieGameFrame;
static std::atomic<uint64_t> g_vrMainMenuGameFrame;

void VRBeginGameFrame(bool paused)
{
    if (!paused)
        g_vrGameFrame.fetch_add(1);
}

void VRNoteCutscene()
{
    g_vrCutsceneGameFrame = g_vrGameFrame.load();
}

void VRNoteMovie()
{
    g_vrMovieGameFrame = g_vrGameFrame.load();
}

// The menus that show characters (episode and trial select, multiplayer) draw
// them through a main camera, in front of a 2D background drawn in the same
// world passes, and the menu into the back buffer: per eye, the background
// filled the view and the menu went on the HUD panel.
void VRNoteMainMenu()
{
    g_vrMainMenuGameFrame = g_vrGameFrame.load();
}

static bool IsVRScenePlaying(const std::atomic<uint64_t>& sceneGameFrame)
{
    return g_vrGameFrame.load() - sceneGameFrame.load() <= VR_SCENE_HOLD_FRAMES;
}

// The world's draw job for one camera (vtable 0x8205071C, slot +0x08), as the
// render scripts' RenderWorld makes it: the camera type at +0x38 indexes the
// screen's cameras, whose draw (CameraImp slot +0x34) it calls with the kinds
// of geometry flagged at +0x3C/+0x3D and the passes at +0x40. It also says
// whether a cutscene ([VR] VRCutsceneScreen), a movie or the main menu plays.
PPC_FUNC_IMPL(__imp__sub_82668928);
PPC_FUNC(sub_82668928)
{
    const uint8_t* pJob = base + ctx.r3.u32;
    uint32_t cameraIndex = *reinterpret_cast<const be<uint32_t>*>(pJob + 0x38);
    uint32_t modeFlags = uint32_t(pJob[0x3C]) | (uint32_t(pJob[0x3D]) << 8);
    uint32_t passFlags = *reinterpret_cast<const be<uint32_t>*>(pJob + 0x40);
    bool cutscene = Config::VRCutsceneScreen && IsVRScenePlaying(g_vrCutsceneGameFrame);
    bool movie = IsVRScenePlaying(g_vrMovieGameFrame);
    bool mainMenu = IsVRScenePlaying(g_vrMainMenuGameFrame);

    g_renderQueue.enqueue(RenderCommands::VRBeginPass{ cameraIndex, modeFlags, passFlags, cutscene, movie, mainMenu });
    __imp__sub_82668928(ctx, base);
    g_renderQueue.enqueue(RenderCommands::VREndPass{});
}

// The first player's position (Sonicteam::Player::Object::Update), for the logs.
static std::mutex g_vrPlayerMutex;
static bool g_vrPlayerValid;
static float g_vrPlayerPosition[3];

void VRNotePlayerPosition(float x, float y, float z)
{
    std::lock_guard lock(g_vrPlayerMutex);
    g_vrPlayerValid = true;
    g_vrPlayerPosition[0] = x;
    g_vrPlayerPosition[1] = y;
    g_vrPlayerPosition[2] = z;
}

// ---------------------------------------------------------------------------
// Render thread
// ---------------------------------------------------------------------------

static bool g_vrAnalysing;

// The fake eye offset of the desktop stereo test (game units, flat frames only).
static float g_vrDebugEyeOffset;

// The camera the render state holds: the last one applied, and the camera
// type of the world pass it was applied in. Passes that do not apply one,
// such as the particles (pe.fxo, AcrobataPrimitive.fxo, drawn into
// framebuffer0 between the world passes), draw through it.
static bool g_vrCameraValid;
static VRCameraSnapshot g_vrCamera;
static uint32_t g_vrCameraType = UINT32_MAX;
static uint32_t g_vrCameraSerial; // Counts the cameras applied, for the patch cache.

// The world pass being drawn (nested passes are not expected; counted).
static int32_t g_vrPassDepth;
static uint32_t g_vrPassCameraIndex;
static uint32_t g_vrPassModeFlags;
static uint32_t g_vrPassFlags;

// The last main camera applied in a world pass, for the logs.
static bool g_vrMainViewValid;
static float g_vrMainView[16];

// The view a main pass applied last, for the horizon lock of the reflection
// cameras (an eye's reflection is its levelled camera mirrored), in both
// eyes' passes. The replay starts from the frame's start, as the left eye's
// pass did, so both eyes level by the same camera.
static bool g_vrLevelViewValid;
static float g_vrLevelView[16];
static bool g_vrLevelViewStartValid;
static float g_vrLevelViewStart[16];
static VRCameraSnapshot g_vrMainCamera;

// The patch of the draw being made for each of its eyes (VRDrawDecision::eyes):
// clip' = clip * C on WVP, P and VP. Cached for the camera applied (its
// serial), the eye (-1 for the desktop test), the test's offset and whether at
// infinity.
struct VRPatchSlot
{
    VRMatrix patch;
    VRMatrix inverse; // For the clip plane.
    bool valid = false;
    bool inverseValid = false;

    // For the patched camera, how an offset on the screen (in normalised
    // device coordinates) maps to the eye's: the game's field of view to the
    // eye's, and the eye's roll. Identity without an eye (the desktop test).
    double screenTransform[4] = { 1.0, 0.0, 0.0, 1.0 };
    bool screenTransformIdentity = true;

    uint32_t serial = UINT32_MAX;
    int32_t eye = -1;
    float offset = 0.0f;
    bool atInfinity = false;
};

static VRPatchSlot g_vrPatches[2];
static const VRShaderInfo* g_vrPatchShader;

// Stereo: the frame is drawn for the left eye as the game's commands run, then
// for the right eye in video.cpp's replay of them; or, in single-pass stereo,
// for both eyes at once.
static bool g_vrStereo;
static bool g_vrSinglePassFrame;
static uint32_t g_vrEye;
static bool g_vrReplaying;
static bool g_vrFrameImmersive; // The right eye was drawn too.
static uint32_t g_vrStereoPatchedDraws; // The left eye's.

// The headset's views, read at the frame's first draw through a main camera
// and kept for both eyes: each eye's transform from the game camera's view
// space, and its frustum (XrProjectionFrustumTerms).
static bool g_vrViewsLatched;
static VRViews g_vrViews;
static VRMatrix g_vrEyeFromView[2];
static double g_vrEyeFrustum[2][4];

// The HUD panel (VRDrawRoute): the frame may draw its HUD apart, and in the
// eye's pass being drawn, the draws through a main camera so far (the HUD
// follows the world) and the HUD draws so far (what is drawn into the back
// buffer after them covers them).
static bool g_vrHudPanel;
static uint32_t g_vrEyeWorldDraws;
static uint32_t g_vrEyeHudDraws;
static uint32_t g_vrFrame2DBeforeWorld; // The left eye's 2D into the back buffer before the world, for the log.

// Split screen: each screen has its own main camera. A frame that applies more
// than one main camera object is drawn flat (the patch stops when the second
// appears), and so are the next ones until a second has passed without one.
static constexpr uint32_t VR_SPLIT_SCREEN_HOLD_FRAMES = 60;
static uint32_t g_vrFrameMainCamera;
static bool g_vrSplitScreenFrame;
static uint32_t g_vrSplitScreenHold;

// Cutscenes, movies and the main menu: the frame's first world pass (before
// anything the patch applies to) says whether one plays, and the frame is then
// drawn flat, for the floating screen. g_vrSceneShown: what the last frame that
// drew the world showed (0 the world per eye, 1 a cutscene, 2 a movie, 3 the
// main menu), for the log.
static bool g_vrSceneLatched;
static bool g_vrSceneFrame;
static uint32_t g_vrSceneShown;

// One pass of the frame, for the detailed log: a world pass (between the
// markers) or a run of draws outside them into the same target.
struct VRPassLog
{
    bool world = false;
    uint32_t cameraIndex = 0;
    uint32_t modeFlags = 0;
    uint32_t passFlags = 0;
    std::string camera; // The camera applied last when the pass drew first.
    std::string target;
    std::string depth;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t draws = 0;
    uint32_t cameraDraws = 0;
    uint32_t perspectiveDraws = 0;
    uint32_t twoDDraws = 0;
    uint32_t patchedDraws = 0;
    uint32_t hudDraws = 0; // On the HUD panel.
    uint32_t coverDraws = 0; // Covering the HUD panel too.
    std::string firstShader; // The first draw through a camera.
    std::string screenShaders; // The first 3 pixel shaders of draws neither through a camera nor 2D.
    uint32_t screenShaderCount = 0;

    // At the first draw declaring g_MatP: the largest difference from the
    // marker's projection (its rows as the registers, and its columns; see
    // CompareVRMatrix), and the last register (c87).
    bool checkedProjection = false;
    float projectionDifferenceRows = 0.0f;
    float projectionDifferenceColumns = 0.0f;
    float projectionW[4]{};

    // At the first draw declaring g_MatV: the same for the view.
    bool checkedView = false;
    float viewDifferenceRows = 0.0f;
    float viewDifferenceColumns = 0.0f;
};

static std::vector<VRPassLog> g_vrFramePasses;
static bool g_vrNewPass = true;

// Counted between the 5 s logs.
struct VRStatistics
{
    uint32_t frames = 0;
    uint32_t worldPasses = 0;
    uint32_t nestedPasses = 0;
    uint32_t draws = 0;
    uint32_t cameraDraws = 0;
    uint32_t perspectiveDraws = 0;
    uint32_t perspectiveOutside = 0;
    uint32_t patchedDraws = 0;
    uint32_t patchedOutside = 0;
    uint32_t immersiveFrames = 0;
    uint32_t flatFrames = 0;
    uint32_t splitScreenFrames = 0;
    uint32_t sceneFrames = 0; // Frames with world passes during a cutscene, a movie or the main menu.
    uint32_t projectionChecks = 0;
    float projectionDifferenceRows = 0.0f;
    float projectionDifferenceColumns = 0.0f;
    uint32_t viewChecks = 0;
    float viewDifferenceRows = 0.0f;
    float viewDifferenceColumns = 0.0f;
    std::unordered_map<std::string, uint32_t> outside; // "shader|camera|target" -> draws
    std::unordered_map<std::string, uint32_t> cameras; // Camera name (type) -> applications.

    // The HUD panel (the left eye's pass).
    uint32_t hudFrames = 0;
    uint32_t hudDraws = 0;
    uint32_t hudImGuiFrames = 0;
    uint32_t overlayDraws = 0; // Fades over the whole view.
    uint32_t coverDraws = 0; // Other draws into the back buffer over the HUD.
    uint32_t backBuffer2DBefore = 0; // 2D into the back buffer before the world (left in the view).
    std::unordered_map<std::string, uint32_t> covering; // Shader -> draws over the HUD.

    // The largest untextured 2D draw into the back buffer (by its bounds), to
    // check the fade test: its vertices, bounds and the target's size.
    float untexturedArea = -1.0f;
    std::string untextured;

    // The render targets the draws through a camera read ("shaders | camera
    // type | target: s<i>=name"), the lens flare and balloon icon draws (one
    // sample of each kind), and the reflection camera against the main one.
    std::unordered_map<std::string, uint32_t> sampling;
    std::unordered_map<std::string, uint32_t> watched;
    std::unordered_map<std::string, std::string> watchedSample;
    std::string reflection;

    // Textures the frame reads before it copies into them (see
    // VROnTextureCopy), by name: the draws and frames that did, the frames of
    // those that copied into them afterwards, the frames since the last copy,
    // and the first readers.
    struct HistoryRead
    {
        uint32_t draws = 0;
        uint32_t frames = 0;
        uint32_t rewritten = 0;
        uint64_t minAge = UINT64_MAX;
        uint64_t maxAge = 0;
        uint32_t readerCount = 0;
        std::string readers;
    };

    std::unordered_map<std::string, HistoryRead> history;

    // Draws neither through a camera nor 2D (the post-processing filters), by
    // shaders, camera type and target.
    std::unordered_map<std::string, uint32_t> screen;

    // Single-pass stereo: the draws made once for both eyes, once per eye, and
    // for the left eye only (into one layer), and those whose render target
    // and depth surface have different layers (drawn for the left eye).
    uint32_t bothEyeDraws = 0;
    uint32_t eachEyeDraws = 0;
    uint32_t leftEyeDraws = 0;
    uint32_t layerMismatches = 0;

    // Single-pass stereo's layers (GetVRLayerCount): the surfaces the draws go
    // into, by name, size, format and layers, with their draws, those drawn
    // per eye (through a main or reflection camera) and the camera types of
    // their passes; and the draws and copies the rule would get wrong.
    struct LayerTarget
    {
        uint32_t draws = 0;
        uint32_t eyeDraws = 0;
        std::set<std::string> passes;
    };

    std::unordered_map<std::string, LayerTarget> layerTargets;
    std::unordered_map<std::string, uint32_t> layerCopies; // "surface -> texture"
    std::unordered_map<std::string, uint32_t> layerProblems;
};

static VRStatistics g_vrStatistics;

// The frame timings (VRNoteFrameTimings, from the game thread), summed
// between the 5 s logs. work: the game thread's time not waiting.
struct VRTimingTotals
{
    uint32_t frames = 0;
    VRFrameTimings sum;
    VRFrameTimings max;
    double work = 0.0;
    double workMax = 0.0;
};

static std::mutex g_vrTimingMutex;
static VRTimingTotals g_vrTimings;

// Textures holding an earlier frame's picture: a frame that reads a texture
// before it copies into it (StretchRect) reads what an earlier frame left
// there, and the right eye's replay what the left eye's pass left. The left
// eye's pass only, with [VR] VRDiagnostics.
static uint64_t g_vrRenderFrame;
static std::unordered_map<const void*, uint64_t> g_vrTextureCopies; // Texture -> the frame that last copied into it.
static std::unordered_set<const void*> g_vrFrameEarlyReads; // Read this frame before a copy into them.

static std::chrono::steady_clock::time_point g_vrLastStatisticsLog = std::chrono::steady_clock::now();
static std::chrono::steady_clock::time_point g_vrLastFrameLog;
static std::unordered_set<uint64_t> g_vrLoggedFrames;
static std::chrono::steady_clock::time_point g_vrStartTime = std::chrono::steady_clock::now();

static const char* GetVRResourceName(const GuestBaseTexture* texture)
{
    if (texture == nullptr)
        return "-";

    return texture->vrName[0] != '\0' ? texture->vrName : "?";
}

static std::string GetVRFormatName(RenderFormat format)
{
    switch (format)
    {
    case RenderFormat::R16G16B16A16_FLOAT: return "RGBA16F";
    case RenderFormat::B8G8R8A8_UNORM: return "BGRA8";
    case RenderFormat::R8G8B8A8_UNORM: return "RGBA8";
    case RenderFormat::R32_FLOAT: return "R32F";
    case RenderFormat::D32_FLOAT_S8_UINT: return "D32S8";
    case RenderFormat::D32_FLOAT: return "D32";
    case RenderFormat::R16G16_FLOAT: return "RG16F";
    case RenderFormat::R16_UINT: return "R16U";
    case RenderFormat::R32_UINT: return "R32U";
    case RenderFormat::R8_UNORM: return "R8";
    default: return fmt::format("format {}", uint32_t(format));
    }
}

// A surface or texture for the layer log: its name, size, format, samples
// and the layers single-pass stereo would give it. A depth surface drawn into
// a texture array's slice is that array's.
static std::string GetVRLayerLabel(const GuestBaseTexture* texture)
{
    if (texture == nullptr)
        return "-";

    std::string label = fmt::format("{} {}x{} {}", GetVRResourceName(texture), texture->width, texture->height, GetVRFormatName(texture->format));

    if (texture->type == ResourceType::RenderTarget || texture->type == ResourceType::DepthStencil)
    {
        auto surface = static_cast<const GuestSurface*>(texture);

        if (surface->sampleCount != RenderSampleCount::COUNT_1)
            label += fmt::format(" x{}", uint32_t(surface->sampleCount));

        if (surface->sliceTexture != nullptr)
            return label + fmt::format(" in slice {} of {}, {} layer(s)", surface->slice, GetVRResourceName(surface->sliceTexture), GetVRLayerCount(surface->sliceTexture));
    }

    return label + fmt::format(", {} layer(s)", GetVRLayerCount(texture));
}

// The layers of what a draw goes into (a depth surface drawn into a texture
// array's slice: the array's).
static uint32_t GetVRDrawLayerCount(const GuestSurface* surface)
{
    if (surface != nullptr && surface->sliceTexture != nullptr)
        return GetVRLayerCount(surface->sliceTexture);

    return GetVRLayerCount(surface);
}

void VRNoteFrameTimings(const VRFrameTimings& t)
{
    double work = std::max(0.0, t.gameFrame - t.headsetWait - t.renderThreadWait - t.gpuWait);

    auto add = [](double& sum, double& max, double value)
        {
            sum += value;
            max = std::max(max, value);
        };

    std::lock_guard lock(g_vrTimingMutex);
    VRTimingTotals& s = g_vrTimings;
    s.frames++;
    add(s.sum.gameFrame, s.max.gameFrame, t.gameFrame);
    add(s.sum.headsetWait, s.max.headsetWait, t.headsetWait);
    add(s.sum.renderThreadWait, s.max.renderThreadWait, t.renderThreadWait);
    add(s.sum.gpuWait, s.max.gpuWait, t.gpuWait);
    add(s.sum.renderSpan, s.max.renderSpan, t.renderSpan);
    add(s.sum.renderBusy, s.max.renderBusy, t.renderBusy);
    add(s.sum.replay, s.max.replay, t.replay);
    add(s.sum.constantUploads, s.max.constantUploads, t.constantUploads);
    add(s.sum.constantKB, s.max.constantKB, t.constantKB);
    add(s.sum.gpu, s.max.gpu, t.gpu);
    add(s.work, s.workMax, work);
}

bool VRIsAnalysingDraws()
{
    return g_vrAnalysing;
}

void VRBeginRenderFrame(bool stereo, bool hudPanel, bool singlePass)
{
    g_vrAnalysing = VR::IsActive() || Config::VRDiagnostics || Config::VRDebugEyeOffset != 0.0f || Config::VRDebugReplay || singlePass;

    g_vrStereo = stereo && g_vrSplitScreenHold == 0;
    g_vrSinglePassFrame = singlePass;
    g_vrHudPanel = hudPanel && g_vrAnalysing && g_vrSplitScreenHold == 0;
    g_vrEyeWorldDraws = 0;
    g_vrEyeHudDraws = 0;
    g_vrFrame2DBeforeWorld = 0;
    g_vrEye = 0;
    g_vrReplaying = false;
    g_vrFrameImmersive = false;
    g_vrStereoPatchedDraws = 0;
    g_vrViewsLatched = false;
    g_vrViews = {};
    g_vrFrameMainCamera = 0;
    g_vrSplitScreenFrame = false;
    g_vrSceneLatched = false;
    g_vrSceneFrame = false;

    // The desktop stereo test: the world's cameras swing sideways by up to
    // [VR] VRDebugEyeOffset game units each way, there and back in 4 s.
    g_vrDebugEyeOffset = 0.0f;

    if (!VR::IsActive() && Config::VRDebugEyeOffset != 0.0f)
    {
        double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_vrStartTime).count();
        g_vrDebugEyeOffset = float(Config::VRDebugEyeOffset * std::sin(seconds * 3.14159265358979 / 2.0));
    }

    g_vrPassDepth = 0;
    g_vrCameraValid = false;
    g_vrCameraType = UINT32_MAX;
    g_vrFramePasses.clear();
    g_vrNewPass = true;

    g_vrRenderFrame++;
    g_vrFrameEarlyReads.clear();

    g_vrLevelViewStartValid = g_vrLevelViewValid;
    memcpy(g_vrLevelViewStart, g_vrLevelView, sizeof(g_vrLevelView));
}

static uint64_t ComputeVRFrameSignature()
{
    uint64_t signature = 1469598103934665603ull;

    auto mix = [&](std::string_view text)
        {
            for (char c : text)
                signature = (signature ^ uint8_t(c)) * 1099511628211ull;

            signature = (signature ^ 0xFF) * 1099511628211ull;
        };

    for (const auto& pass : g_vrFramePasses)
    {
        mix(pass.world ? GetVRCameraTypeName(pass.cameraIndex) : "-");
        mix(pass.camera);
        mix(pass.target);
    }

    return signature;
}

static void LogVRFrame()
{
    LOGFN("[VR] Frame structure ({} passes; camera types are the render scripts', cameras the names of the camera objects applied):", g_vrFramePasses.size());

    for (size_t i = 0; i < g_vrFramePasses.size(); i++)
    {
        const VRPassLog& pass = g_vrFramePasses[i];

        std::string checks;

        if (pass.checkedProjection)
        {
            checks += fmt::format(" P vs c84: {:.2g} by rows, {:.2g} by columns; c87 ({:.3f} {:.3f} {:.3f} {:.3f}).",
                pass.projectionDifferenceRows, pass.projectionDifferenceColumns,
                pass.projectionW[0], pass.projectionW[1], pass.projectionW[2], pass.projectionW[3]);
        }

        if (pass.checkedView)
            checks += fmt::format(" V vs c76: {:.2g} by rows, {:.2g} by columns.", pass.viewDifferenceRows, pass.viewDifferenceColumns);

        LOGFN("[VR]   #{} {}: camera {}, into {} {}x{} (depth {}). Draws {}, through a camera {} (perspective {}, patched {}), 2D {} (on the HUD panel {}, covering it {}); first camera shader {}; screen shaders {}.{}",
            i,
            pass.world ? fmt::format("world pass {} (mode {:X}, passes {:X})", GetVRCameraTypeName(pass.cameraIndex), pass.modeFlags, pass.passFlags) : std::string("outside"),
            pass.camera.empty() ? "-" : pass.camera,
            pass.target, pass.width, pass.height, pass.depth,
            pass.draws, pass.cameraDraws, pass.perspectiveDraws, pass.patchedDraws, pass.twoDDraws, pass.hudDraws, pass.coverDraws,
            pass.firstShader.empty() ? "-" : pass.firstShader, pass.screenShaders.empty() ? "-" : pass.screenShaders, checks);
    }
}

static void LogVRStatistics()
{
    VRStatistics& s = g_vrStatistics;

    LOGFN("[VR] Last 5 s: {} frames, {} world passes ({} nested). Draws {}, through a camera {} (perspective {}, of which outside the world passes {}); patched {} ({} outside the world passes).",
        s.frames, s.worldPasses, s.nestedPasses, s.draws, s.cameraDraws, s.perspectiveDraws, s.perspectiveOutside, s.patchedDraws, s.patchedOutside);

    {
        VRTimingTotals t;
        {
            std::lock_guard lock(g_vrTimingMutex);
            t = g_vrTimings;
            g_vrTimings = {};
        }

        if (t.frames != 0)
        {
            double n = t.frames;

            LOGFN("[VR] Last 5 s, timings per frame in ms, mean (max): game thread {:.2f} ({:.2f}), waiting for the headset (flat: the window) {:.2f}, for the render thread {:.2f}, "
                "for the GPU {:.2f}, otherwise busy {:.2f} ({:.2f}). Render thread {:.2f} ({:.2f}), busy {:.2f} ({:.2f}), of which the right eye's replay {:.2f} ({:.2f}) "
                "and shader constant uploads {:.2f} ({:.2f}; {:.0f} KB). GPU {:.2f} ({:.2f}).",
                t.sum.gameFrame / n, t.max.gameFrame, t.sum.headsetWait / n, t.sum.renderThreadWait / n, t.sum.gpuWait / n, t.work / n, t.workMax,
                t.sum.renderSpan / n, t.max.renderSpan, t.sum.renderBusy / n, t.max.renderBusy, t.sum.replay / n, t.max.replay,
                t.sum.constantUploads / n, t.max.constantUploads, t.sum.constantKB / n, t.sum.gpu / n, t.max.gpu);
        }
    }

    if (s.immersiveFrames != 0 || s.flatFrames != 0)
    {
        LOGFN("[VR] Last 5 s, headset: {} frames drawn per eye, {} on the floating screen ({} with several main cameras: split screen; {} with world passes during a cutscene, movie or the main menu).",
            s.immersiveFrames, s.flatFrames, s.splitScreenFrames, s.sceneFrames);
    }

    if (s.bothEyeDraws != 0 || s.eachEyeDraws != 0 || s.leftEyeDraws != 0)
    {
        LOGFN("[VR] Last 5 s, single-pass stereo: {} draws for both eyes at once, {} once per eye, {} for the left eye only (one layer), {} of them into a render target and depth of different layers.",
            s.bothEyeDraws, s.eachEyeDraws, s.leftEyeDraws, s.layerMismatches);
    }

    if (s.hudFrames != 0 || s.backBuffer2DBefore != 0)
    {
        LOGFN("[VR] Last 5 s, HUD panel: {} frames with a HUD, {} draws on the panel, ImGui in {} frames; {} fades over the whole view, {} other draws covering the panel; {} 2D draws into the back buffer before the world (left in the view).",
            s.hudFrames, s.hudDraws, s.hudImGuiFrames, s.overlayDraws, s.coverDraws, s.backBuffer2DBefore);

        std::vector<std::pair<std::string, uint32_t>> covering(s.covering.begin(), s.covering.end());
        std::sort(covering.begin(), covering.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        for (size_t i = 0; i < covering.size() && i < 5; i++)
            LOGFN("[VR] Last 5 s, draws covering the HUD panel: {} x{}.", covering[i].first, covering[i].second);
    }

    if (!s.untextured.empty())
        LOGFN("[VR] Last 5 s, largest untextured 2D draw into the back buffer: {}.", s.untextured);

    if (!s.sampling.empty())
    {
        std::vector<std::pair<std::string, uint32_t>> sampling(s.sampling.begin(), s.sampling.end());
        std::sort(sampling.begin(), sampling.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        for (size_t i = 0; i < sampling.size() && i < 24; i++)
            LOGFN("[VR] Last 5 s, draws through a camera reading render targets: {} x{}.", sampling[i].first, sampling[i].second);
    }

    if (!s.history.empty())
    {
        std::vector<std::pair<std::string, VRStatistics::HistoryRead>> history(s.history.begin(), s.history.end());
        std::sort(history.begin(), history.end(), [](const auto& a, const auto& b) { return a.second.frames > b.second.frames; });

        for (size_t i = 0; i < history.size() && i < 16; i++)
        {
            const auto& [name, h] = history[i];
            LOGFN("[VR] Last 5 s, texture read before the frame copies into it: {} in {} frames ({} draws), copied into later in {} of them; {}-{} frames since its last copy; read as{}.",
                name, h.frames, h.draws, h.rewritten, h.minAge, h.maxAge, h.readers);
        }
    }
    else if (s.frames != 0)
    {
        LOGN("[VR] Last 5 s: no texture read before the frame copies into it.");
    }

    if (!s.screen.empty())
    {
        std::vector<std::pair<std::string, uint32_t>> screen(s.screen.begin(), s.screen.end());
        std::sort(screen.begin(), screen.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        for (size_t i = 0; i < screen.size() && i < 32; i++)
            LOGFN("[VR] Last 5 s, draws neither through a camera nor 2D: {} x{}.", screen[i].first, screen[i].second);
    }

    if (!s.layerTargets.empty())
    {
        std::vector<std::pair<std::string, VRStatistics::LayerTarget>> targets(s.layerTargets.begin(), s.layerTargets.end());
        std::sort(targets.begin(), targets.end(), [](const auto& a, const auto& b) { return a.second.draws > b.second.draws; });

        for (size_t i = 0; i < targets.size() && i < 32; i++)
        {
            const auto& [label, t] = targets[i];

            std::string passes;
            for (const auto& pass : t.passes)
                passes += fmt::format("{}{}", passes.empty() ? "" : ", ", pass);

            LOGFN("[VR] Last 5 s, layers: {}: {} draws, {} of them per eye; passes {}.", label, t.draws, t.eyeDraws, passes);
        }

        std::vector<std::pair<std::string, uint32_t>> copies(s.layerCopies.begin(), s.layerCopies.end());
        std::sort(copies.begin(), copies.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        for (size_t i = 0; i < copies.size() && i < 24; i++)
            LOGFN("[VR] Last 5 s, layers, copy: {} x{}.", copies[i].first, copies[i].second);

        std::vector<std::pair<std::string, uint32_t>> problems(s.layerProblems.begin(), s.layerProblems.end());
        std::sort(problems.begin(), problems.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        for (size_t i = 0; i < problems.size() && i < 16; i++)
            LOGFN("[VR] Last 5 s, layers, {} x{}.", problems[i].first, problems[i].second);

        if (problems.empty())
            LOGN("[VR] Last 5 s, layers: no draw or copy the rule gets wrong.");
    }

    for (const auto& [key, count] : s.watched)
        LOGFN("[VR] Last 5 s, {} x{}; first: {}.", key, count, s.watchedSample[key]);

    if (!s.reflection.empty())
        LOGFN("[VR] Last 5 s, reflection camera: {}", s.reflection);

    LOGFN("[VR] Last 5 s, marker checks (the camera's matrix by rows or by columns as the registers): projection {} (largest difference from c84 {:.2g} by rows, {:.2g} by columns), view {} (from c76 {:.2g}, {:.2g}).",
        s.projectionChecks, s.projectionDifferenceRows, s.projectionDifferenceColumns,
        s.viewChecks, s.viewDifferenceRows, s.viewDifferenceColumns);

    if (!s.cameras.empty())
    {
        std::vector<std::pair<std::string, uint32_t>> cameras(s.cameras.begin(), s.cameras.end());
        std::sort(cameras.begin(), cameras.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        std::string text;
        for (const auto& [name, count] : cameras)
            text += fmt::format("{}{} x{}", text.empty() ? "" : ", ", name, count);

        LOGFN("[VR] Last 5 s, cameras applied: {}.", text);
    }

    if (!s.outside.empty())
    {
        std::vector<std::pair<std::string, uint32_t>> outside(s.outside.begin(), s.outside.end());
        std::sort(outside.begin(), outside.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        for (size_t i = 0; i < outside.size() && i < 10; i++)
            LOGFN("[VR] Last 5 s, perspective draws outside the world passes: {} x{}.", outside[i].first, outside[i].second);
    }

    if (g_vrMainViewValid)
    {
        const VRCameraSnapshot& c = g_vrMainCamera;
        const float* p = c.projection;

        LOGFN("[VR] Last main camera: {} projection, FOV {:.4f}, aspect {:.1f}:{:.1f}, near {:.3f}, far {:.1f}, clip plane {}. "
            "P rows ({:.4f} {:.4f} {:.4f} {:.4f}) ({:.4f} {:.4f} {:.4f} {:.4f}) ({:.4f} {:.4f} {:.4f} {:.4f}) ({:.4f} {:.4f} {:.4f} {:.4f}).",
            c.projectionType == 0 ? "perspective" : (c.projectionType == 1 ? "orthographic" : "other"),
            c.fov, c.aspectWidth, c.aspectHeight, c.nearZ, c.farZ, c.clipPlaneEnabled ? "on" : "off",
            p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
    }

    // The player in the main camera's view: its distance gives the game's units.
    {
        bool playerValid;
        float player[3];
        {
            std::lock_guard lock(g_vrPlayerMutex);
            playerValid = g_vrPlayerValid;
            memcpy(player, g_vrPlayerPosition, sizeof(player));
        }

        if (playerValid && g_vrMainViewValid)
        {
            VRMatrix view = VRViewToRowVectors(g_vrMainView);
            double viewSpace[3];

            for (int j = 0; j < 3; j++)
                viewSpace[j] = player[0] * view.m[0][j] + player[1] * view.m[1][j] + player[2] * view.m[2][j] + view.m[3][j];

            VRMatrix inverse;
            bool inverted = VRMatrixInvert(view, inverse);

            LOGFN("[VR] Player at {:.1f} {:.1f} {:.1f}; in the main camera's view {:.1f} {:.1f} {:.1f} (distance {:.1f}); camera at {:.1f} {:.1f} {:.1f}.",
                player[0], player[1], player[2], viewSpace[0], viewSpace[1], viewSpace[2],
                std::sqrt(viewSpace[0] * viewSpace[0] + viewSpace[1] * viewSpace[1] + viewSpace[2] * viewSpace[2]),
                inverted ? inverse.m[3][0] : 0.0, inverted ? inverse.m[3][1] : 0.0, inverted ? inverse.m[3][2] : 0.0);
        }
    }

    s = {};
}

void VREndRenderFrame()
{
    if (!g_vrAnalysing)
        return;

    VRStatistics& s = g_vrStatistics;
    s.frames++;

    if (g_vrEyeHudDraws != 0)
        s.hudFrames++;

    // 2D left in the view because it came before the world.
    if (g_vrEyeWorldDraws != 0)
        s.backBuffer2DBefore += g_vrFrame2DBeforeWorld;

    if (g_vrSplitScreenFrame)
    {
        if (g_vrSplitScreenHold == 0 && VR::IsActive())
            LOGN("[VR] Several main cameras (split screen): drawn on the floating screen.");

        g_vrSplitScreenHold = VR_SPLIT_SCREEN_HOLD_FRAMES;
        s.splitScreenFrames++;
    }
    else if (g_vrSplitScreenHold > 0 && --g_vrSplitScreenHold == 0 && VR::IsActive())
    {
        LOGN("[VR] One main camera again: drawn per eye.");
    }

    if (VR::IsActive())
    {
        if (g_vrFrameImmersive)
            s.immersiveFrames++;
        else
            s.flatFrames++;

        s.sceneFrames += g_vrSceneFrame;
    }

    if (Config::VRDiagnostics)
    {
        auto now = std::chrono::steady_clock::now();

        // Each frame structure once (the passes, their cameras and targets),
        // at most one every 5 s.
        if (!g_vrFramePasses.empty() && now - g_vrLastFrameLog >= std::chrono::seconds(5))
        {
            uint64_t signature = ComputeVRFrameSignature();

            if (g_vrLoggedFrames.size() < 256 && g_vrLoggedFrames.insert(signature).second)
            {
                g_vrLastFrameLog = now;
                LogVRFrame();
            }
        }

        if (now - g_vrLastStatisticsLog >= std::chrono::seconds(5))
        {
            g_vrLastStatisticsLog = now;
            LogVRStatistics();
        }
    }
    else
    {
        s = {};
    }
}

void VRProcSetCamera(uint32_t slot)
{
    g_vrCamera = g_vrCameraRing[slot % VR_CAMERA_RING_SIZE];
    g_vrCameraValid = true;
    g_vrCameraType = g_vrPassDepth > 0 ? g_vrPassCameraIndex : UINT32_MAX;
    g_vrCameraSerial++;

    if (g_vrCameraType == 0)
    {
        memcpy(g_vrLevelView, g_vrCamera.view, sizeof(g_vrLevelView));
        g_vrLevelViewValid = true;
    }

    if (!g_vrAnalysing || g_vrReplaying)
        return;

    // Split screen: a second main camera object in the frame.
    if (g_vrPassDepth > 0 && g_vrPassCameraIndex == 0)
    {
        if (g_vrFrameMainCamera == 0)
            g_vrFrameMainCamera = g_vrCamera.guestAddress;
        else if (g_vrFrameMainCamera != g_vrCamera.guestAddress)
            g_vrSplitScreenFrame = true;
    }

    std::string key = g_vrCamera.name;

    if (g_vrPassDepth > 0)
    {
        key += fmt::format(" ({})", GetVRCameraTypeName(g_vrPassCameraIndex));

        if (g_vrPassCameraIndex == 0)
        {
            memcpy(g_vrMainView, g_vrCamera.view, sizeof(g_vrMainView));
            g_vrMainViewValid = true;
            g_vrMainCamera = g_vrCamera;
        }
    }

    g_vrStatistics.cameras[key]++;

    // The reflection camera against the last main camera (row vectors): Vr * V^-1
    // is a reflection in world space if Vr = R * V, V^-1 * Vr one in the main
    // camera's view space if Vr = V * F.
    if (Config::VRDiagnostics && g_vrPassDepth > 0 && (g_vrPassCameraIndex == 11 || g_vrPassCameraIndex == 12) &&
        g_vrStatistics.reflection.empty() && g_vrMainViewValid)
    {
        auto format = [](const VRMatrix& matrix)
            {
                std::string text;

                for (int i = 0; i < 4; i++)
                    text += fmt::format("({:.4f} {:.4f} {:.4f} {:.4f})", matrix.m[i][0], matrix.m[i][1], matrix.m[i][2], matrix.m[i][3]);

                return text;
            };

        VRMatrix view = VRViewToRowVectors(g_vrMainView);
        VRMatrix reflectionView = VRViewToRowVectors(g_vrCamera.view);
        VRMatrix inverse;

        if (VRMatrixInvert(view, inverse))
        {
            const VRMatrix& r = reflectionView;
            double determinant =
                r.m[0][0] * (r.m[1][1] * r.m[2][2] - r.m[1][2] * r.m[2][1]) -
                r.m[0][1] * (r.m[1][0] * r.m[2][2] - r.m[1][2] * r.m[2][0]) +
                r.m[0][2] * (r.m[1][0] * r.m[2][1] - r.m[1][1] * r.m[2][0]);

            // The clip plane is given in clip space: in world space it is
            // (Vr * Pr) * plane (a column), and R the reflection through it.
            VRMatrix reflectionViewProjection = VRMatrixMultiply(reflectionView, VRProjectionToRowVectors(g_vrCamera.projection));
            double plane[4]{};

            for (int i = 0; i < 4; i++)
            {
                for (int j = 0; j < 4; j++)
                    plane[i] += reflectionViewProjection.m[i][j] * g_vrCamera.clipPlane[j];
            }

            double length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
            std::string flip = "-";

            if (length > 1e-9)
            {
                for (double& value : plane)
                    value /= length;

                VRMatrix reflection = VRMatrixIdentity();

                for (int i = 0; i < 3; i++)
                {
                    for (int j = 0; j < 3; j++)
                        reflection.m[i][j] -= 2.0 * plane[i] * plane[j];

                    reflection.m[3][i] = -2.0 * plane[3] * plane[i];
                }

                flip = format(VRMatrixMultiply(VRMatrixMultiply(inverse, reflection), reflectionView));
            }

            g_vrStatistics.reflection = fmt::format("{} ({}), {} projection, clip plane {} ({:.4f} {:.4f} {:.4f} {:.4f}), in world space ({:.4f} {:.4f} {:.4f} {:.4f}); view determinant {:.4f}; "
                "Vr*V^-1 {}; V^-1*Vr {}; V^-1*R*Vr {}; P {}; main P {}.",
                g_vrCamera.name, GetVRCameraTypeName(g_vrPassCameraIndex), g_vrCamera.projectionType == 0 ? "perspective" : "other",
                g_vrCamera.clipPlaneEnabled ? "on" : "off", g_vrCamera.clipPlane[0], g_vrCamera.clipPlane[1], g_vrCamera.clipPlane[2], g_vrCamera.clipPlane[3],
                plane[0], plane[1], plane[2], plane[3],
                determinant, format(VRMatrixMultiply(reflectionView, inverse)), format(VRMatrixMultiply(inverse, reflectionView)), flip,
                format(VRProjectionToRowVectors(g_vrCamera.projection)), format(VRProjectionToRowVectors(g_vrMainCamera.projection)));
        }
    }
}

void VRProcBeginPass(uint32_t cameraIndex, uint32_t modeFlags, uint32_t passFlags, bool cutscene, bool movie, bool mainMenu)
{
    // The frame's first world pass: a cutscene, a movie or the main menu keeps
    // it flat.
    if (!g_vrSceneLatched && !g_vrReplaying)
    {
        g_vrSceneLatched = true;
        g_vrSceneFrame = cutscene || movie || mainMenu;

        uint32_t shown = cutscene ? 1 : (movie ? 2 : (mainMenu ? 3 : 0));

        if (shown != g_vrSceneShown && (VR::IsActive() || Config::VRDebugEyeOffset != 0.0f))
        {
            static const char* messages[] =
            {
                "[VR] The cutscene, movie or main menu is over.",
                "[VR] A cutscene plays: drawn on the floating screen.",
                "[VR] A movie plays: drawn on the floating screen.",
                "[VR] The main menu shows: drawn on the floating screen."
            };

            LOGN(messages[shown]);
        }

        g_vrSceneShown = shown;
    }

    if (g_vrPassDepth++ > 0)
    {
        g_vrStatistics.nestedPasses += !g_vrReplaying;
        return;
    }

    g_vrPassCameraIndex = cameraIndex;
    g_vrPassModeFlags = modeFlags;
    g_vrPassFlags = passFlags;
    g_vrStatistics.worldPasses += !g_vrReplaying;
    g_vrNewPass = true;
}

void VRProcEndPass()
{
    if (g_vrPassDepth > 0 && --g_vrPassDepth == 0)
        g_vrNewPass = true;
}

// The w column of the shader's projecting matrix (clip w = dot(position, it)).
// (0, 0, 0, 1) for orthographic projections, through affine world and view.
static bool IsVRPerspective(const VRShaderInfo& info, const uint32_t* constants)
{
    int16_t reg = info.matWVP >= 0 ? info.matWVP : (info.matVP >= 0 ? info.matVP : info.matP);
    const uint32_t* w = constants + (reg + 3) * 4;

    return std::abs(LoadConstant(&w[0])) + std::abs(LoadConstant(&w[1])) + std::abs(LoadConstant(&w[2])) > 1e-6f ||
        std::abs(LoadConstant(&w[3]) - 1.0f) > 1e-6f;
}

// The largest difference between a marker matrix, as the camera stores it,
// and the matrix a shader was given at a register: with the stored rows as
// the registers (a matrix for column vectors), and with its columns.
static void CompareVRMatrix(const float* matrix, const uint32_t* constants, int16_t reg, float& differenceRows, float& differenceColumns)
{
    differenceRows = 0.0f;
    differenceColumns = 0.0f;

    for (int k = 0; k < 4; k++)
    {
        for (int j = 0; j < 4; j++)
        {
            float value = LoadConstant(&constants[(reg + k) * 4 + j]);
            differenceRows = std::max(differenceRows, std::abs(matrix[k * 4 + j] - value));
            differenceColumns = std::max(differenceColumns, std::abs(matrix[j * 4 + k] - value));
        }
    }
}

// The headset's views for the frame, once (both eyes use them). False when the
// headset has none to give (not tracking yet): the frame is drawn flat.
static bool LatchVRViews()
{
    if (g_vrViewsLatched)
        return g_vrViews.valid;

    g_vrViewsLatched = true;
    VR::GetViews(g_vrViews);

    if (!g_vrViews.valid)
        return false;

    float unitsPerMeter = std::clamp(Config::VRWorldScale.Value, 1.0f, 10000.0f);

    for (int i = 0; i < 2; i++)
    {
        const VRViews::Eye& eye = g_vrViews.eyes[i];
        XrMatrix eyeFromView = XrMatrixEyeFromView(eye.orientation, eye.position, unitsPerMeter);
        g_vrEyeFromView[i] = VRMatrixFromFloats(eyeFromView.m);

        float terms[4];
        XrProjectionFrustumTerms(eye.angleLeft, eye.angleRight, eye.angleUp, eye.angleDown, terms);

        for (int j = 0; j < 4; j++)
            g_vrEyeFrustum[i][j] = terms[j];
    }

    return true;
}

// The horizon lock for a camera's view (row vectors): the rotation L of its
// view space for which V * L is the camera levelled, without its roll
// ([VR] VRLockRoll), or without its pitch and roll ([VR] VRLockPitch), the
// world's up being +y. The eyes look out of the levelled camera (E' = L * E),
// so the horizon stays level and only the head tilts it. Identity when the
// camera looks straight up or down, where its heading is undefined.
static VRMatrix GetVRHorizonLock(const float* values)
{
    VRMatrix lock = VRMatrixIdentity();

    if (!Config::VRLockRoll && !Config::VRLockPitch)
        return lock;

    // The camera's right, up and back axes in the world: the view's columns.
    VRMatrix view = VRViewToRowVectors(values);
    double axes[3][3];

    for (int i = 0; i < 3; i++)
    {
        double length = 0.0;

        for (int k = 0; k < 3; k++)
        {
            axes[i][k] = view.m[k][i];
            length += axes[i][k] * axes[i][k];
        }

        length = std::sqrt(length);

        if (length < 1e-9)
            return lock;

        for (int k = 0; k < 3; k++)
            axes[i][k] /= length;
    }

    double forward[3] = { -axes[2][0], -axes[2][1], -axes[2][2] };
    double level[3][3];

    if (Config::VRLockPitch)
    {
        // The heading alone; looking straight down or up, the camera's up gives it.
        double x = forward[0];
        double z = forward[2];

        if (x * x + z * z < 0.05 * 0.05)
        {
            double sign = forward[1] < 0.0 ? 1.0 : -1.0;
            x = sign * axes[1][0];
            z = sign * axes[1][2];
        }

        double length = std::sqrt(x * x + z * z);

        if (length < 1e-6)
            return lock;

        x /= length;
        z /= length;

        // Right = forward x up, up = +y, back = -forward.
        double right[3] = { -z, 0.0, x };
        double up[3] = { 0.0, 1.0, 0.0 };
        double back[3] = { -x, 0.0, -z };

        memcpy(level[0], right, sizeof(right));
        memcpy(level[1], up, sizeof(up));
        memcpy(level[2], back, sizeof(back));
    }
    else
    {
        // The forward axis kept, the right axis flattened onto the floor.
        double right[3] = { -forward[2], 0.0, forward[0] };
        double length = std::sqrt(right[0] * right[0] + right[2] * right[2]);

        if (length < 0.05)
            return lock;

        right[0] /= length;
        right[2] /= length;

        // Up = right x forward.
        double up[3] =
        {
            right[1] * forward[2] - right[2] * forward[1],
            right[2] * forward[0] - right[0] * forward[2],
            right[0] * forward[1] - right[1] * forward[0]
        };

        memcpy(level[0], right, sizeof(right));
        memcpy(level[1], up, sizeof(up));
        memcpy(level[2], axes[2], sizeof(axes[2]));
    }

    // V * L has the levelled axes as its columns: L = transpose(axes) * level.
    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 3; j++)
            lock.m[i][j] = axes[i][0] * level[j][0] + axes[i][1] * level[j][1] + axes[i][2] * level[j][2];
    }

    return lock;
}

// C = P^-1 * E * P' for the camera applied (row vectors: clip' = clip * C).
// In stereo, E is the eye's transform from the camera's view space and P' the
// camera's projection with the eye's frustum, and E goes through the horizon
// lock first (a reflection camera's from the main camera's view); for the
// desktop test, E moves the eye along the view's x axis by the offset and
// P' = P. At infinity, E
// keeps only the eye's rotation: for what the game places at a distance in a
// direction and means to be infinitely far (the sun of the lens flare).
// Computed into the draw's slot for that eye (VRDrawDecision::eyes).
static bool UpdateVRPatch(uint32_t slot, int32_t eye, bool atInfinity)
{
    VRPatchSlot& p = g_vrPatches[slot];

    if (p.serial == g_vrCameraSerial && p.eye == eye && p.offset == g_vrDebugEyeOffset && p.atInfinity == atInfinity)
        return p.valid;

    p.serial = g_vrCameraSerial;
    p.eye = eye;
    p.offset = g_vrDebugEyeOffset;
    p.atInfinity = atInfinity;
    p.valid = false;
    p.inverseValid = false;
    p.screenTransform[0] = 1.0;
    p.screenTransform[1] = 0.0;
    p.screenTransform[2] = 0.0;
    p.screenTransform[3] = 1.0;
    p.screenTransformIdentity = true;

    VRMatrix projection = VRProjectionToRowVectors(g_vrCamera.projection);
    VRMatrix inverseProjection;

    if (!VRMatrixInvert(projection, inverseProjection))
        return false;

    VRMatrix eyeFromView = VRMatrixIdentity();
    VRMatrix eyeProjection = projection;

    if (eye >= 0)
    {
        const float* levelView = IsVRReflectionCameraType(g_vrCameraType)
            ? (g_vrLevelViewValid ? g_vrLevelView : nullptr)
            : g_vrCamera.view;

        eyeFromView = g_vrEyeFromView[eye];

        if (levelView != nullptr)
            eyeFromView = VRMatrixMultiply(GetVRHorizonLock(levelView), eyeFromView);

        // The eye's frustum with the game's depth terms (its near and far
        // planes, and reverse Z). x and y keep the game's signs, the
        // off-centre terms its handedness (w = -z for a right-handed view).
        const double* frustum = g_vrEyeFrustum[eye];
        double signX = projection.m[0][0] < 0.0 ? -1.0 : 1.0;
        double signY = projection.m[1][1] < 0.0 ? -1.0 : 1.0;
        double signW = projection.m[2][3] > 0.0 ? -1.0 : 1.0;

        eyeProjection.m[0][0] = signX * frustum[0];
        eyeProjection.m[1][1] = signY * frustum[1];
        eyeProjection.m[2][0] = signX * signW * frustum[2];
        eyeProjection.m[2][1] = signY * signW * frustum[3];
    }
    else
    {
        eyeFromView.m[3][0] = -g_vrDebugEyeOffset;
    }

    if (atInfinity)
    {
        eyeFromView.m[3][0] = 0.0;
        eyeFromView.m[3][1] = 0.0;
        eyeFromView.m[3][2] = 0.0;
    }

    p.patch = VRMatrixMultiply(VRMatrixMultiply(inverseProjection, eyeFromView), eyeProjection);

    if (IsVRReflectionCameraType(g_vrCameraType))
    {
        // A reflection camera is the main camera mirrored through the water's
        // plane and turned upright, which mirrors its view's x axis: Vr = R * V * G,
        // G the flip of x (the water's shaders read its picture flipped in x).
        // Its projection is the main camera's. Each eye's is the eye's camera
        // mirrored the same way: the clip positions of the mirrored world are
        // the main camera's through S = P^-1 * G * P, so C_r = S^-1 * C * S.
        VRMatrix flip = VRMatrixIdentity();
        flip.m[0][0] = -1.0;

        VRMatrix mirror = VRMatrixMultiply(VRMatrixMultiply(inverseProjection, flip), projection);
        VRMatrix inverseMirror;

        if (!VRMatrixInvert(mirror, inverseMirror))
            return false;

        p.patch = VRMatrixMultiply(VRMatrixMultiply(inverseMirror, p.patch), mirror);
    }
    else if (eye >= 0)
    {
        // Offsets on the screen: through the game's field of view to a direction,
        // turned by the eye's roll against the camera (the camera's up in the
        // eye's view; the levelled camera's, so that with the horizon lock the
        // quads stand upright in the levelled world), and through the eye's
        // field of view back to the screen.
        double upX = g_vrEyeFromView[eye].m[1][0];
        double upY = g_vrEyeFromView[eye].m[1][1];
        double length = std::sqrt(upX * upX + upY * upY);

        if (length > 1e-9 && projection.m[0][0] != 0.0 && projection.m[1][1] != 0.0)
        {
            double cosine = upY / length;
            double sine = -upX / length;
            double x = eyeProjection.m[0][0];
            double y = eyeProjection.m[1][1];

            p.screenTransform[0] = x * cosine / projection.m[0][0];
            p.screenTransform[1] = -x * sine / projection.m[1][1];
            p.screenTransform[2] = y * sine / projection.m[0][0];
            p.screenTransform[3] = y * cosine / projection.m[1][1];
            p.screenTransformIdentity = false;
        }
    }

    p.inverseValid = VRMatrixInvert(p.patch, p.inverse);
    p.valid = true;

    return true;
}

// The lens flare is drawn while the sun is in the eye's view, as the game
// draws it while the sun is on its screen (off it, its visibility test's quad
// is off the screen too, and the glow is not drawn). The game decides by its
// camera, which the head may face away from. The shader divides the sun's
// point by its w itself and draws with w = 1: with the sun behind the eye,
// the glow would be drawn mirrored in front of it, and with the sun nearly
// square to the eye's direction, the glow and the test's black quad, shaped
// as the sky there looks (SetVRSunVertexTransform), would cover the view.
// The sun's clip position through the patch: its direction (g_MatW's
// translation) through g_MatV's rotation and g_MatP, then C (the slot's).
static bool IsVRSunInEyeView(const VRPatchSlot& p, const VRShaderInfo& info, const uint32_t* constants)
{
    if (info.matW < 0 || info.matV < 0 || info.matP < 0 || !p.valid)
        return true;

    double direction[3];
    double view[4];

    for (int k = 0; k < 3; k++)
        direction[k] = LoadConstant(&constants[(info.matW + k) * 4 + 3]);

    for (int k = 0; k < 3; k++)
    {
        view[k] = 0.0;

        for (int j = 0; j < 3; j++)
            view[k] += LoadConstant(&constants[(info.matV + k) * 4 + j]) * direction[j];
    }

    view[3] = 1.0;

    double eyeClip[4] = {};

    for (int i = 0; i < 4; i++)
    {
        double clip = 0.0;

        for (int j = 0; j < 4; j++)
            clip += LoadConstant(&constants[(info.matP + i) * 4 + j]) * view[j];

        for (int k = 0; k < 4; k++)
            eyeClip[k] += clip * p.patch.m[i][k];
    }

    double w = eyeClip[3];
    return w > 0.0 && std::abs(eyeClip[0]) <= w && std::abs(eyeClip[1]) <= w;
}

// The first two floats of each vertex of a quad the shader places on the
// screen around a projected point, mapped for the eye (VRDrawDecision): the
// shader's offset from the point is D * (x, y) + t in normalised device
// coordinates, which the screen transform A maps; (x, y) becomes
// D^-1 * A * D * (x, y) + D^-1 * (A - I) * t.
static void SetVRVertexTransform(VRDrawDecision::Eye& decision, const VRPatchSlot& p, double scaleX, double scaleY, double offsetX, double offsetY)
{
    const double* a = p.screenTransform;

    if (p.screenTransformIdentity || scaleX == 0.0 || scaleY == 0.0)
        return;

    decision.transformVertices = true;
    decision.vertexTransform[0] = float(a[0]);
    decision.vertexTransform[1] = float(a[1] * scaleY / scaleX);
    decision.vertexTransform[2] = float(((a[0] - 1.0) * offsetX + a[1] * offsetY) / scaleX);
    decision.vertexTransform[3] = float(a[2] * scaleX / scaleY);
    decision.vertexTransform[4] = float(a[3]);
    decision.vertexTransform[5] = float((a[2] * offsetX + (a[3] - 1.0) * offsetY) / scaleY);
}

// The lens flare's glow (and its visibility test's quad), for the eye: shaped
// as the sky around the sun's direction s looks from the eye, as the game
// lays it on its screen around the sun's point, so that it keeps its size and
// shape and turns with the world in a field of view much wider than the
// game's. The game's offset (x, y * W/H) in normalised device coordinates is,
// at the screen's centre, the direction s + x / P00 * u + y * W/H / P11 * v,
// with v the camera's up and u its right in the plane facing s, which the
// eye's projection (the patch C at infinity) maps projectively to the eye's
// normalised device coordinates. The shader adds the offsets to the sun's
// point.
static void SetVRSunVertexTransform(VRDrawDecision::Eye& decision, const VRPatchSlot& p, const VRShaderInfo& info, const uint32_t* constants, double aspect)
{
    if (!g_vrStereo || !p.valid || info.matW < 0 || info.matV < 0 || info.matP < 0 || aspect <= 0.0)
        return;

    // The game's projection as its registers hold it (register k: clip component k).
    double projection[4][4];

    for (int k = 0; k < 4; k++)
    {
        for (int j = 0; j < 4; j++)
            projection[k][j] = LoadConstant(&constants[(info.matP + k) * 4 + j]);
    }

    if (projection[0][0] == 0.0 || projection[1][1] == 0.0)
        return;

    // The sun's direction in the camera's view space.
    double sun[3];

    for (int k = 0; k < 3; k++)
    {
        sun[k] = 0.0;

        for (int j = 0; j < 3; j++)
            sun[k] += LoadConstant(&constants[(info.matV + k) * 4 + j]) * LoadConstant(&constants[(info.matW + j) * 4 + 3]);
    }

    double length = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);

    if (length < 1e-9)
        return;

    for (double& value : sun)
        value /= length;

    auto cross = [](const double* a, const double* b, double* out)
    {
        out[0] = a[1] * b[2] - a[2] * b[1];
        out[1] = a[2] * b[0] - a[0] * b[2];
        out[2] = a[0] * b[1] - a[1] * b[0];
    };

    auto normalise = [](double* a)
    {
        double l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);

        if (l < 1e-6)
            return false;

        a[0] /= l;
        a[1] /= l;
        a[2] /= l;
        return true;
    };

    // v: the camera's up in the plane facing the sun; u = s x v, its right.
    // With the sun overhead, from the camera's right instead.
    double up[3] = { -sun[1] * sun[0], 1.0 - sun[1] * sun[1], -sun[1] * sun[2] };
    double right[3];

    if (normalise(up))
    {
        cross(sun, up, right);
    }
    else
    {
        right[0] = 1.0 - sun[0] * sun[0];
        right[1] = -sun[0] * sun[1];
        right[2] = -sun[0] * sun[2];

        if (!normalise(right))
            return;

        cross(right, sun, up);
    }

    // The points the offsets (1, 0), (0, 1) and (0, 0) stand for (the shader
    // places the sun 1000 units away), as columns a, b and c.
    double columns[3][4];

    for (int k = 0; k < 3; k++)
    {
        columns[0][k] = 1000.0 * right[k] / projection[0][0];
        columns[1][k] = 1000.0 * up[k] * aspect / projection[1][1];
        columns[2][k] = 1000.0 * sun[k];
    }

    columns[0][3] = 0.0;
    columns[1][3] = 0.0;
    columns[2][3] = 1.0;

    // The eye's clip x, y and w of each: sum_i C[i][k] * (register i . column).
    double homography[3][3];
    const int components[3] = { 0, 1, 3 };

    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            double value = 0.0;

            for (int i = 0; i < 4; i++)
            {
                double clip = 0.0;

                for (int j = 0; j < 4; j++)
                    clip += projection[i][j] * columns[c][j];

                value += p.patch.m[i][components[r]] * clip;
            }

            homography[r][c] = value;
        }
    }

    double w = homography[2][2];

    if (w <= 0.0)
        return;

    // Its linear part at the sun (the derivative of the eye's normalised device
    // coordinates by the offsets, the sun's point taken off): the shader
    // draws with w = 1, so the texture is spread flat on the screen, and the
    // glow must stay a parallelogram centred on the sun, or its texture's
    // centre (on the quad's diagonal) would leave the sun as the quad turned
    // into a trapezoid towards the edges of the view, uncovering the test's
    // black quad. y back to the game's units (its y * W/H).
    double sunX = homography[0][2] / w;
    double sunY = homography[1][2] / w;

    decision.transformVertices = true;

    for (int c = 0; c < 2; c++)
    {
        decision.vertexTransform[c] = float((homography[0][c] - sunX * homography[2][c]) / w);
        decision.vertexTransform[3 + c] = float((homography[1][c] - sunY * homography[2][c]) / (w * aspect));
    }

    decision.vertexTransform[2] = 0.0f;
    decision.vertexTransform[5] = 0.0f;
}

bool VRIsStereoFrame(VRViews& views)
{
    if (!g_vrStereo || g_vrSplitScreenFrame || g_vrSceneFrame || !g_vrViewsLatched || !g_vrViews.valid || g_vrStereoPatchedDraws == 0)
        return false;

    views = g_vrViews;
    return true;
}

void VRBeginReplay()
{
    // The camera state as the frame began; the recorded markers rebuild it.
    g_vrReplaying = true;
    g_vrEye = 1;
    g_vrPassDepth = 0;
    g_vrCameraValid = false;
    g_vrCameraType = UINT32_MAX;
    g_vrEyeWorldDraws = 0;
    g_vrEyeHudDraws = 0;

    g_vrLevelViewValid = g_vrLevelViewStartValid;
    memcpy(g_vrLevelView, g_vrLevelViewStart, sizeof(g_vrLevelView));
}

void VREndReplay()
{
    g_vrReplaying = false;
    g_vrEye = 0;
    g_vrFrameImmersive = true;
}

void VRNoteImmersiveFrame()
{
    g_vrFrameImmersive = true;
}

void VRNoteStereoDraw(VRStereoDraw draw, bool layerMismatch)
{
    if (!Config::VRDiagnostics)
        return;

    VRStatistics& s = g_vrStatistics;

    switch (draw)
    {
    case VRStereoDraw::BothEyes:
        s.bothEyeDraws++;
        break;
    case VRStereoDraw::EachEye:
        s.eachEyeDraws++;
        break;
    default:
        s.leftEyeDraws++;
        break;
    }

    s.layerMismatches += layerMismatch;
}

static const char* GetVRShaderName(const GuestShader* shader)
{
    return shader != nullptr && shader->shaderCacheEntry != nullptr ? shader->shaderCacheEntry->filename : "?";
}

// The file name and the hash's first 8 digits (as in vr_shader_constants.txt):
// a shader found in several files has the name of one of them.
static std::string GetVRShaderLabel(const GuestShader* shader)
{
    if (shader == nullptr || shader->shaderCacheEntry == nullptr)
        return "?";

    std::string_view file(shader->shaderCacheEntry->filename);
    size_t slash = file.find_last_of('/');

    return fmt::format("{}#{:08X}", slash == std::string_view::npos ? file : file.substr(slash + 1), uint32_t(shader->shaderCacheEntry->hash >> 32));
}

// The bounds of a DrawPrimitiveUP's positions (the first two floats of each
// vertex: the CSD's are in the back buffer's pixels).
static bool GetVRVertexBounds(const VRDrawState& state, float& minX, float& minY, float& maxX, float& maxY)
{
    if (state.vertices == nullptr || state.vertexCount == 0 || state.vertexStride < 8)
        return false;

    minX = minY = FLT_MAX;
    maxX = maxY = -FLT_MAX;

    for (uint32_t i = 0; i < state.vertexCount; i++)
    {
        const uint8_t* vertex = state.vertices + size_t(i) * state.vertexStride;
        float x = *reinterpret_cast<const be<float>*>(vertex);
        float y = *reinterpret_cast<const be<float>*>(vertex + 4);

        minX = std::min(minX, x);
        minY = std::min(minY, y);
        maxX = std::max(maxX, x);
        maxY = std::max(maxY, y);
    }

    return true;
}

// A fade (or a dimmed background): one untextured 2D quad covering the whole
// screen. CSD's untextured draws (CPlatformMarathon::DrawNoTex) have positions
// and colours only, 12 bytes a vertex. It stays over the whole view, in each
// eye: over the panel only, the world would show around it.
static bool IsVRFullViewOverlay(const VRDrawState& state, bool record)
{
    bool untextured = state.vertexStride == 12 || (state.pixelShader != nullptr && state.pixelShader->vr.parsed && !state.pixelShader->vr.sampled);
    float minX, minY, maxX, maxY;

    if (!untextured || state.renderTarget == nullptr || !GetVRVertexBounds(state, minX, minY, maxX, maxY))
        return false;

    float width = float(state.renderTarget->width);
    float height = float(state.renderTarget->height);
    bool overlay = state.vertexCount <= 6 && minX <= 2.0f && minY <= 2.0f && maxX >= width - 2.0f && maxY >= height - 2.0f;

    // The largest one, for the log.
    VRStatistics& s = g_vrStatistics;
    float area = std::max(0.0f, std::min(maxX, width) - std::max(minX, 0.0f)) * std::max(0.0f, std::min(maxY, height) - std::max(minY, 0.0f));

    if (record && Config::VRDiagnostics && area > s.untexturedArea)
    {
        const VRShaderInfo* info = state.vertexShader != nullptr && state.vertexShader->vr.parsed ? &state.vertexShader->vr : nullptr;
        std::string dimensions = "-";

        if (info != nullptr && info->rtDimensions >= 0)
        {
            const uint32_t* c = state.vertexShaderConstants + info->rtDimensions * 4;
            dimensions = fmt::format("({:.4g} {:.4g} {:.4g} {:.4g})", LoadConstant(&c[0]), LoadConstant(&c[1]), LoadConstant(&c[2]), LoadConstant(&c[3]));
        }

        s.untexturedArea = area;
        s.untextured = fmt::format("{} / {}, {} vertices of {} bytes, x {:.1f} to {:.1f}, y {:.1f} to {:.1f}, into {}x{}, g_RTDimensions {}: {}",
            GetVRShaderName(state.vertexShader), GetVRShaderName(state.pixelShader), state.vertexCount, state.vertexStride,
            minX, maxX, minY, maxY, state.renderTarget->width, state.renderTarget->height, dimensions, overlay ? "a fade over the whole view" : "on the panel");
    }

    return overlay;
}

// The HUD panel's route for a draw into the back buffer (see VRDrawRoute):
// the 2D shader set goes on the panel, but for fades; anything else drawn over
// the panel's HUD covers it too, but for the world's own draws (3D markers),
// which the panel is over in the headset.
static VRDrawRoute RouteVRHudDraw(const VRDrawState& state, bool twoD, bool worldDraw)
{
    VRStatistics& s = g_vrStatistics;
    bool record = !g_vrReplaying;

    if (!state.intoBackBuffer || !g_vrHudPanel || g_vrSplitScreenFrame || g_vrSceneFrame)
        return VRDrawRoute::Draw;

    if (g_vrEyeWorldDraws == 0)
    {
        g_vrFrame2DBeforeWorld += record && twoD;
        return VRDrawRoute::Draw;
    }

    bool overlay = twoD && IsVRFullViewOverlay(state, record);

    if (twoD && !overlay)
    {
        g_vrEyeHudDraws++;
        s.hudDraws += record;
        return g_vrReplaying ? VRDrawRoute::Skip : VRDrawRoute::Hud;
    }

    if (!overlay && (g_vrEyeHudDraws == 0 || worldDraw))
        return VRDrawRoute::Draw;

    if (record)
    {
        if (overlay)
        {
            s.overlayDraws++;
        }
        else
        {
            s.coverDraws++;

            if (Config::VRDiagnostics && s.covering.size() < 64)
                s.covering[fmt::format("{} / {}", GetVRShaderName(state.vertexShader), GetVRShaderName(state.pixelShader))]++;
        }
    }

    return g_vrReplaying ? VRDrawRoute::Draw : VRDrawRoute::DrawAndHud;
}

VRDrawRoute VROnImGui()
{
    if (!g_vrHudPanel || g_vrSplitScreenFrame || g_vrSceneFrame || g_vrEyeWorldDraws == 0)
        return VRDrawRoute::Draw;

    if (g_vrReplaying)
        return VRDrawRoute::Skip;

    g_vrStatistics.hudImGuiFrames++;
    return VRDrawRoute::Hud;
}

void VROnTextureCopy(const GuestBaseTexture* texture, const GuestSurface* source)
{
    if (!g_vrAnalysing || g_vrReplaying || !Config::VRDiagnostics || texture == nullptr)
        return;

    // Single-pass stereo's layers: a copy into fewer layers than the surface
    // has would lose the right eye's picture.
    if (source != nullptr)
    {
        VRStatistics& s = g_vrStatistics;
        std::string copy = fmt::format("{} -> {}", GetVRLayerLabel(source), GetVRLayerLabel(texture));

        if (GetVRLayerCount(texture) < GetVRDrawLayerCount(source) && s.layerProblems.size() < 256)
            s.layerProblems["copies into fewer layers: " + copy]++;

        if (s.layerCopies.size() < 256 || s.layerCopies.find(copy) != s.layerCopies.end())
            s.layerCopies[copy]++;
    }

    if (g_vrFrameEarlyReads.erase(texture) != 0)
    {
        auto history = g_vrStatistics.history.find(GetVRResourceName(texture));

        if (history != g_vrStatistics.history.end())
            history->second.rewritten++;
    }

    g_vrTextureCopies[texture] = g_vrRenderFrame;
}

void VRForgetResource(const void* resource)
{
    g_vrTextureCopies.erase(resource);
    g_vrFrameEarlyReads.erase(resource);
}

VRDrawDecision VROnDraw(const VRDrawState& state)
{
    VRStatistics& s = g_vrStatistics;
    const VRShaderInfo* info = state.vertexShader != nullptr && state.vertexShader->vr.parsed ? &state.vertexShader->vr : nullptr;
    bool usesCamera = info != nullptr && info->UsesCamera();

    // The 2D set, but for its pixel shader under a vertex shader projecting
    // through the camera (csd3D: CSD scenes placed in the world).
    bool twoD = (info != nullptr && info->twoD) || (!usesCamera && state.pixelShader != nullptr && state.pixelShader->vr.twoD);
    bool perspective = usesCamera && IsVRPerspective(*info, state.vertexShaderConstants);
    bool inPass = g_vrPassDepth > 0;

    // The patch: perspective draws through a main camera, in its world pass
    // or after it (the render state keeps the camera), and through the
    // reflection cameras. In stereo, from the first one on, with the
    // headset's views (the frame is flat without).
    bool patch = false;
    bool perspectiveCamera = perspective && !twoD && g_vrCameraValid && g_vrCamera.projectionType == 0;
    bool worldDraw = perspectiveCamera && IsVRMainCameraType(g_vrCameraType);
    bool reflectionDraw = perspectiveCamera && IsVRReflectionCameraType(g_vrCameraType);

    if (worldDraw)
        g_vrEyeWorldDraws++;

    VRDrawDecision decision;

    // The eyes the draw reaches: the pass's (the left eye, or the right in the
    // replay), or in single-pass stereo both. For the desktop test, the eye
    // offset moves the only eye, or in single-pass stereo the right one (the
    // window shows its layer).
    uint32_t eyeCount = g_vrSinglePassFrame ? 2 : 1;

    if (worldDraw || reflectionDraw)
    {
        // The lens flare places the sun 10 m (its glow) or 1 km (its
        // visibility test) away in its direction: at infinity for the eyes,
        // or the glow would slide off the test's quad, drawn black. The sky
        // too, or its sun would slide off the glow.
        bool atInfinity = info->lensFlare || IsVRSkyCameraType(g_vrCameraType);

        for (uint32_t slot = 0; slot < eyeCount; slot++)
        {
            bool eyePatch = false;

            if (g_vrSceneFrame)
                eyePatch = false;
            else if (g_vrStereo)
                eyePatch = !g_vrSplitScreenFrame && LatchVRViews() && UpdateVRPatch(slot, int32_t(g_vrSinglePassFrame ? slot : g_vrEye), atInfinity);
            else if (g_vrDebugEyeOffset != 0.0f && slot + 1 == eyeCount)
                eyePatch = UpdateVRPatch(slot, -1, atInfinity);

            decision.eyes[slot].patch = eyePatch;
            patch |= eyePatch;
        }
    }

    if (patch)
        g_vrPatchShader = info;

    decision.route = RouteVRHudDraw(state, twoD, worldDraw);

    // Quads placed on the screen around a projected point: the patch moves the
    // point into the eye's view; their offsets from it turn with the eye
    // (SetVRVertexTransform), or, for the sun's glow, are laid on the sky
    // (SetVRSunVertexTransform). The lens flare's elements but the glow at
    // the sun are a camera's, which a head does not have: skipped.
    if (patch && worldDraw && state.vertices != nullptr && (info->lensFlare || info->balloonIcon || info->csd3D))
    {
        float width = 0.0f;
        float height = 0.0f;

        if (info->rtDimensions >= 0)
        {
            const uint32_t* dimensions = state.vertexShaderConstants + info->rtDimensions * 4;
            width = LoadConstant(&dimensions[0]);
            height = LoadConstant(&dimensions[1]);
        }

        // Its position along the line from the sun through the screen's
        // centre (1 at the sun): the third texture coordinate (+0x24).
        float along = info->lensFlare && state.vertexStride >= 0x28 ? float(*reinterpret_cast<const be<float>*>(state.vertices + 0x24)) : 1.0f;

        for (uint32_t slot = 0; slot < eyeCount; slot++)
        {
            VRDrawDecision::Eye& eye = decision.eyes[slot];
            const VRPatchSlot& p = g_vrPatches[slot];

            if (!eye.patch)
                continue;

            if (info->lensFlare)
            {
                if (std::abs(along - 1.0f) > 0.01f || !IsVRSunInEyeView(p, *info, state.vertexShaderConstants))
                    eye.skip = true;
                else if (height > 0.0f)
                    SetVRSunVertexTransform(eye, p, *info, state.vertexShaderConstants, width / height);
            }
            else if (info->balloonIcon)
            {
                SetVRVertexTransform(eye, p, 15.0, 30.0, 0.0, 0.0);
            }
            else if (width > 0.0f && height > 0.0f)
            {
                SetVRVertexTransform(eye, p, 2.0 / width, -2.0 / height, -1.0, 1.0);
            }
        }
    }

    // Skipped by every eye it reaches; in single-pass stereo, drawn once per
    // eye when the eyes differ in their vertices or in whether they draw it.
    if (decision.eyes[0].skip && (eyeCount == 1 || decision.eyes[1].skip))
    {
        decision.route = VRDrawRoute::Skip;
    }
    else if (eyeCount == 2)
    {
        decision.eachEye = decision.eyes[0].transformVertices || decision.eyes[1].transformVertices ||
            decision.eyes[0].skip != decision.eyes[1].skip;
    }

    if (g_vrReplaying)
        return decision;

    g_vrStereoPatchedDraws += patch && g_vrStereo;

    s.draws++;
    s.cameraDraws += usesCamera;
    s.perspectiveDraws += perspective;
    s.patchedDraws += patch;
    s.patchedOutside += patch && !inPass;

    if (perspective && !inPass)
    {
        s.perspectiveOutside++;

        if (Config::VRDiagnostics && s.outside.size() < 256)
        {
            const char* file = state.vertexShader->shaderCacheEntry != nullptr ? state.vertexShader->shaderCacheEntry->filename : "?";
            s.outside[fmt::format("{} | camera {} ({}) | into {}", file, g_vrCameraValid ? g_vrCamera.name : "-",
                g_vrCameraType != UINT32_MAX ? GetVRCameraTypeName(g_vrCameraType) : "-", GetVRResourceName(state.renderTarget))]++;
        }
    }

    if (!Config::VRDiagnostics)
        return decision;

    // The frame's passes, for the detailed log.
    const char* target = GetVRResourceName(state.renderTarget);

    // Single-pass stereo's layers: what the draw goes into, and whether the
    // rule would lose an eye (a draw through the game's camera into one layer)
    // or pair a render target and a depth surface of different layers. HUD
    // draws go into the HUD panel's texture, which has one layer.
    {
        bool eyeDraw = (worldDraw || reflectionDraw) && decision.route != VRDrawRoute::Hud;
        const char* passName = inPass ? GetVRCameraTypeName(g_vrPassCameraIndex) : "outside";

        for (const GuestSurface* surface : { state.renderTarget, state.depthStencil })
        {
            if (surface == nullptr)
                continue;

            std::string label = GetVRLayerLabel(surface);

            if (s.layerTargets.size() >= 256 && s.layerTargets.find(label) == s.layerTargets.end())
                continue;

            VRStatistics::LayerTarget& t = s.layerTargets[label];
            t.draws++;
            t.eyeDraws += eyeDraw;
            t.passes.insert(passName);
        }

        uint32_t colorLayers = state.renderTarget != nullptr ? GetVRDrawLayerCount(state.renderTarget) : 2;
        uint32_t depthLayers = state.depthStencil != nullptr ? GetVRDrawLayerCount(state.depthStencil) : 2;

        if (s.layerProblems.size() < 256)
        {
            if (state.renderTarget != nullptr && state.depthStencil != nullptr && colorLayers != depthLayers)
            {
                s.layerProblems[fmt::format("render target and depth of different layers: {} / {} | pass {}",
                    GetVRLayerLabel(state.renderTarget), GetVRLayerLabel(state.depthStencil), passName)]++;
            }

            if (eyeDraw && std::min(colorLayers, depthLayers) < 2)
            {
                s.layerProblems[fmt::format("draws through the {} camera into one layer: {} / depth {} | pass {} | {}",
                    GetVRCameraTypeName(g_vrCameraType), GetVRLayerLabel(state.renderTarget), GetVRLayerLabel(state.depthStencil),
                    passName, GetVRShaderName(state.vertexShader))]++;
            }
        }
    }

    // The draws whose look depends on the camera beyond its matrices.
    {
        const char* vertexShaderName = GetVRShaderName(state.vertexShader);
        const char* pixelShaderName = GetVRShaderName(state.pixelShader);
        const char* cameraType = inPass ? GetVRCameraTypeName(g_vrPassCameraIndex) :
            (g_vrCameraType != UINT32_MAX ? GetVRCameraTypeName(g_vrCameraType) : "-");

        // The textures the pixel shader samples (all those bound if it was not parsed).
        uint16_t samplers = state.pixelShader != nullptr && state.pixelShader->vr.parsed ? state.pixelShader->vr.samplers : 0xFFFF;

        if (usesCamera && state.textures != nullptr && s.sampling.size() < 256)
        {
            std::string read;

            for (int i = 0; i < 16; i++)
            {
                const GuestTexture* texture = state.textures[i];

                if (texture != nullptr && texture->vrName[0] != '\0' && (samplers & (1u << i)) != 0)
                    read += fmt::format(" s{}={}", i, texture->vrName);
            }

            if (!read.empty())
                s.sampling[fmt::format("{} / {} | {}{} | into {}:{}", vertexShaderName, pixelShaderName, cameraType, inPass ? "" : " (held)", target, read)]++;
        }

        // Textures an earlier frame copied into, read before this frame does.
        for (int i = 0; state.textures != nullptr && i < 16; i++)
        {
            const GuestTexture* texture = state.textures[i];

            if (texture == nullptr || (samplers & (1u << i)) == 0)
                continue;

            auto copy = g_vrTextureCopies.find(texture);

            if (copy == g_vrTextureCopies.end() || copy->second == g_vrRenderFrame)
                continue;

            if (s.history.size() >= 256 && s.history.find(GetVRResourceName(texture)) == s.history.end())
                continue;

            VRStatistics::HistoryRead& h = s.history[GetVRResourceName(texture)];
            uint64_t age = g_vrRenderFrame - copy->second;

            h.draws++;
            h.frames += g_vrFrameEarlyReads.insert(texture).second;
            h.minAge = std::min(h.minAge, age);
            h.maxAge = std::max(h.maxAge, age);

            if (h.readerCount < 4)
            {
                std::string reader = fmt::format(" s{} of {} / {} | {}{} | into {};", i, GetVRShaderLabel(state.vertexShader), GetVRShaderLabel(state.pixelShader),
                    cameraType, inPass ? "" : " (held)", target);

                if (h.readers.find(reader) == std::string::npos)
                {
                    h.readers += reader;
                    h.readerCount++;
                }
            }
        }

        // The post-processing filters.
        if (!usesCamera && !twoD && s.screen.size() < 256)
        {
            s.screen[fmt::format("{} / {} | {}{} | into {}", GetVRShaderLabel(state.vertexShader), GetVRShaderLabel(state.pixelShader),
                cameraType, inPass ? "" : " (held)", target)]++;
        }

        if (strstr(vertexShaderName, "lensflare") != nullptr || strstr(vertexShaderName, "balloonicon") != nullptr)
        {
            std::string key = fmt::format("{} / {} | {}{} | into {} | {}{}", vertexShaderName, pixelShaderName, cameraType, inPass ? "" : " (held)",
                target, perspective ? "perspective" : "not perspective", patch ? ", patched" : "");

            // The lens flare's elements are a draw each: the first vertex of the
            // first 8 draws; the balloon icon's first 4 vertices.
            bool lensFlare = strstr(vertexShaderName, "lensflare") != nullptr;
            uint32_t drawIndex = s.watched[key]++;

            if (drawIndex == 0 || (lensFlare && drawIndex < 8))
            {
                std::string sample = drawIndex != 0 ? s.watchedSample[key] + " |" : std::string();
                sample += state.vertices != nullptr ? fmt::format(" UP, {} vertices of {} bytes:", state.vertexCount, state.vertexStride) : std::string(" vertex buffer");

                for (uint32_t v = 0; state.vertices != nullptr && v < std::min(state.vertexCount, lensFlare ? 1u : 4u); v++)
                {
                    sample += " (";

                    for (uint32_t f = 0; f < state.vertexStride / 4 && f < 16; f++)
                    {
                        uint32_t bits = *reinterpret_cast<const be<uint32_t>*>(state.vertices + size_t(v) * state.vertexStride + f * 4);
                        float value;
                        memcpy(&value, &bits, sizeof(value));
                        sample += std::isfinite(value) && (value == 0.0f || std::abs(value) > 1e-20f) ? fmt::format("{}{:.4g}", f ? " " : "", value) : fmt::format("{}#{:08X}", f ? " " : "", bits);
                    }

                    sample += ")";
                }

                auto column = [&](int16_t reg)
                    {
                        const uint32_t* c = state.vertexShaderConstants + reg * 4;
                        return fmt::format("({:.4g} {:.4g} {:.4g} {:.4g})", LoadConstant(&c[3]), LoadConstant(&c[7]), LoadConstant(&c[11]), LoadConstant(&c[15]));
                    };

                if (info != nullptr && info->matW >= 0 && drawIndex == 0)
                    sample += fmt::format("; g_MatW .w {}", column(info->matW));

                if (info != nullptr && info->matWVP >= 0)
                    sample += fmt::format("; g_MatWVP .w {}", column(info->matWVP));

                if (info != nullptr && info->rtDimensions >= 0 && drawIndex == 0)
                {
                    const uint32_t* c = state.vertexShaderConstants + info->rtDimensions * 4;
                    sample += fmt::format("; g_RTDimensions ({:.4g} {:.4g} {:.4g} {:.4g})", LoadConstant(&c[0]), LoadConstant(&c[1]), LoadConstant(&c[2]), LoadConstant(&c[3]));
                }

                s.watchedSample[key] = sample;
            }
        }
    }

    if (g_vrNewPass || g_vrFramePasses.empty() || g_vrFramePasses.back().target != target)
    {
        g_vrNewPass = false;

        if (g_vrFramePasses.size() < 512)
        {
            VRPassLog& pass = g_vrFramePasses.emplace_back();
            pass.world = inPass;
            pass.cameraIndex = g_vrPassCameraIndex;
            pass.modeFlags = g_vrPassModeFlags;
            pass.passFlags = g_vrPassFlags;
            pass.target = target;
            pass.depth = GetVRResourceName(state.depthStencil);
            pass.width = state.renderTarget != nullptr ? state.renderTarget->width : 0;
            pass.height = state.renderTarget != nullptr ? state.renderTarget->height : 0;
        }
    }

    if (g_vrFramePasses.empty() || g_vrFramePasses.size() >= 512)
        return decision;

    VRPassLog& pass = g_vrFramePasses.back();
    pass.draws++;
    pass.cameraDraws += usesCamera;
    pass.perspectiveDraws += perspective;
    pass.twoDDraws += twoD;
    pass.patchedDraws += patch;
    pass.hudDraws += decision.route == VRDrawRoute::Hud;
    pass.coverDraws += decision.route == VRDrawRoute::DrawAndHud;

    if (pass.camera.empty() && g_vrCameraValid)
        pass.camera = g_vrCamera.name;

    if (usesCamera && pass.firstShader.empty())
        pass.firstShader = state.vertexShader->shaderCacheEntry != nullptr ? state.vertexShader->shaderCacheEntry->filename : "?";

    if (!usesCamera && !twoD && pass.screenShaderCount < 3)
    {
        std::string pixelShaderLabel = GetVRShaderLabel(state.pixelShader);

        if (pass.screenShaders.find(pixelShaderLabel) == std::string::npos)
        {
            pass.screenShaders += fmt::format("{}{}", pass.screenShaders.empty() ? "" : ", ", pixelShaderLabel);
            pass.screenShaderCount++;
        }
    }

    if (inPass && g_vrCameraValid)
    {
        if (!pass.checkedProjection && info != nullptr && info->matP >= 0)
        {
            pass.checkedProjection = true;
            CompareVRMatrix(g_vrCamera.projection, state.vertexShaderConstants, info->matP, pass.projectionDifferenceRows, pass.projectionDifferenceColumns);

            for (int j = 0; j < 4; j++)
                pass.projectionW[j] = LoadConstant(&state.vertexShaderConstants[(info->matP + 3) * 4 + j]);

            s.projectionChecks++;
            s.projectionDifferenceRows = std::max(s.projectionDifferenceRows, pass.projectionDifferenceRows);
            s.projectionDifferenceColumns = std::max(s.projectionDifferenceColumns, pass.projectionDifferenceColumns);
        }

        if (!pass.checkedView && info != nullptr && info->matV >= 0)
        {
            pass.checkedView = true;
            CompareVRMatrix(g_vrCamera.view, state.vertexShaderConstants, info->matV, pass.viewDifferenceRows, pass.viewDifferenceColumns);

            s.viewChecks++;
            s.viewDifferenceRows = std::max(s.viewDifferenceRows, pass.viewDifferenceRows);
            s.viewDifferenceColumns = std::max(s.viewDifferenceColumns, pass.viewDifferenceColumns);
        }
    }

    return decision;
}

void VRPatchVertexConstants(const uint32_t* original, uint32_t* constants, uint32_t eye)
{
    const VRShaderInfo* info = g_vrPatchShader;
    const VRPatchSlot& p = g_vrPatches[eye & 1];

    if (info == nullptr || !p.valid)
        return;

    // R'_k = sum_i C[i][k] R_i, for the registers R_0..R_3 of each matrix
    // projecting through the camera. The registers are read from the game's
    // constants: a shader may declare only the first of a matrix's registers
    // (those it reads), and the copy hold only those.
    for (int16_t reg : { info->matWVP, info->matP, info->matVP })
    {
        if (reg < 0)
            continue;

        double source[4][4];

        for (int i = 0; i < 4; i++)
        {
            for (int j = 0; j < 4; j++)
                source[i][j] = LoadConstant(&original[(reg + i) * 4 + j]);
        }

        for (int k = 0; k < 4; k++)
        {
            for (int j = 0; j < 4; j++)
            {
                double value = 0.0;

                for (int i = 0; i < 4; i++)
                    value += p.patch.m[i][k] * source[i][j];

                StoreConstant(&constants[(reg + k) * 4 + j], float(value));
            }
        }
    }
}

void VRPatchClipPlane(float* plane, uint32_t eye)
{
    const VRPatchSlot& p = g_vrPatches[eye & 1];

    if (!p.valid || !p.inverseValid)
        return;

    // The plane is a column the clip positions are dotted with: p * q = (p * C) * (C^-1 * q).
    double source[4] = { plane[0], plane[1], plane[2], plane[3] };

    for (int i = 0; i < 4; i++)
    {
        double value = 0.0;

        for (int j = 0; j < 4; j++)
            value += p.inverse.m[i][j] * source[j];

        plane[i] = float(value);
    }
}
