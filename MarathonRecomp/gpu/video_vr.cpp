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

#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>
#include <string>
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
    info.twoD = baseName == "csd.fxo" || baseName == "csdBG.fxo" || baseName == "font.fxo" || baseName == "gindows.fxo";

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
        static constexpr char RegisterPrefixes[] = { 'b', 'i', 'c', 's' };

        for (uint32_t i = 0; i < constantCount; i++)
        {
            uint32_t entryOffset = constantInfoOffset + i * ConstantInfoSize;
            if (entryOffset + ConstantInfoSize > tableSize)
                break;

            const uint8_t* entry = table + entryOffset;
            uint32_t nameOffset = *reinterpret_cast<const be<uint32_t>*>(entry);
            uint16_t registerSet = *reinterpret_cast<const be<uint16_t>*>(entry + 4);
            uint16_t registerIndex = *reinterpret_cast<const be<uint16_t>*>(entry + 6);
            uint16_t registerCount = *reinterpret_cast<const be<uint16_t>*>(entry + 8);

            if (nameOffset >= tableSize)
                continue;

            std::string_view name(reinterpret_cast<const char*>(table + nameOffset), strnlen(reinterpret_cast<const char*>(table + nameOffset), tableSize - nameOffset));

            if (dumping)
                dump += fmt::format(" {} {}{}x{}", name, registerSet < std::size(RegisterPrefixes) ? RegisterPrefixes[registerSet] : '?', registerIndex, registerCount);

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
    if (texture == nullptr || name == nullptr)
        return;

    strncpy(texture->vrName, name, sizeof(texture->vrName) - 1);
    texture->vrName[sizeof(texture->vrName) - 1] = '\0';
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

// The world's draw job for one camera (vtable 0x8205071C, slot +0x08), as the
// render scripts' RenderWorld makes it: the camera type at +0x38 indexes the
// screen's cameras, whose draw (CameraImp slot +0x34) it calls with the kinds
// of geometry flagged at +0x3C/+0x3D and the passes at +0x40.
PPC_FUNC_IMPL(__imp__sub_82668928);
PPC_FUNC(sub_82668928)
{
    const uint8_t* pJob = base + ctx.r3.u32;
    uint32_t cameraIndex = *reinterpret_cast<const be<uint32_t>*>(pJob + 0x38);
    uint32_t modeFlags = uint32_t(pJob[0x3C]) | (uint32_t(pJob[0x3D]) << 8);
    uint32_t passFlags = *reinterpret_cast<const be<uint32_t>*>(pJob + 0x40);

    g_renderQueue.enqueue(RenderCommands::VRBeginPass{ cameraIndex, modeFlags, passFlags });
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
static VRCameraSnapshot g_vrMainCamera;

// The patch of the draw being made: clip' = clip * C on WVP, P and VP. Cached
// for the camera applied (its serial), the eye (-1 for the desktop test) and
// the test's offset.
static VRMatrix g_vrPatch;
static bool g_vrPatchValid;
static uint32_t g_vrPatchSerial = UINT32_MAX;
static int32_t g_vrPatchEye = -1;
static float g_vrPatchOffset;
static const VRShaderInfo* g_vrPatchShader;

// Stereo: the frame is drawn for the left eye as the game's commands run, then
// for the right eye in video.cpp's replay of them.
static bool g_vrStereo;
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

// Split screen: each screen has its own main camera. A frame that applies more
// than one main camera object is drawn flat (the patch stops when the second
// appears), and so are the next ones until a second has passed without one.
static constexpr uint32_t VR_SPLIT_SCREEN_HOLD_FRAMES = 60;
static uint32_t g_vrFrameMainCamera;
static bool g_vrSplitScreenFrame;
static uint32_t g_vrSplitScreenHold;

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
    std::string firstShader; // The first draw through a camera.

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
    uint32_t projectionChecks = 0;
    float projectionDifferenceRows = 0.0f;
    float projectionDifferenceColumns = 0.0f;
    uint32_t viewChecks = 0;
    float viewDifferenceRows = 0.0f;
    float viewDifferenceColumns = 0.0f;
    std::unordered_map<std::string, uint32_t> outside; // "shader|camera|target" -> draws
    std::unordered_map<std::string, uint32_t> cameras; // Camera name (type) -> applications.
};

static VRStatistics g_vrStatistics;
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

bool VRIsAnalysingDraws()
{
    return g_vrAnalysing;
}

void VRBeginRenderFrame(bool stereo)
{
    g_vrAnalysing = VR::IsActive() || Config::VRDiagnostics || Config::VRDebugEyeOffset != 0.0f;

    g_vrStereo = stereo && g_vrSplitScreenHold == 0;
    g_vrEye = 0;
    g_vrReplaying = false;
    g_vrFrameImmersive = false;
    g_vrStereoPatchedDraws = 0;
    g_vrViewsLatched = false;
    g_vrViews = {};
    g_vrFrameMainCamera = 0;
    g_vrSplitScreenFrame = false;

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

        LOGFN("[VR]   #{} {}: camera {}, into {} {}x{} (depth {}). Draws {}, through a camera {} (perspective {}, patched {}), 2D {}; first camera shader {}.{}",
            i,
            pass.world ? fmt::format("world pass {} (mode {:X}, passes {:X})", GetVRCameraTypeName(pass.cameraIndex), pass.modeFlags, pass.passFlags) : std::string("outside"),
            pass.camera.empty() ? "-" : pass.camera,
            pass.target, pass.width, pass.height, pass.depth,
            pass.draws, pass.cameraDraws, pass.perspectiveDraws, pass.patchedDraws, pass.twoDDraws,
            pass.firstShader.empty() ? "-" : pass.firstShader, checks);
    }
}

static void LogVRStatistics()
{
    VRStatistics& s = g_vrStatistics;

    LOGFN("[VR] Last 5 s: {} frames, {} world passes ({} nested). Draws {}, through a camera {} (perspective {}, of which outside the world passes {}); patched {} ({} outside the world passes).",
        s.frames, s.worldPasses, s.nestedPasses, s.draws, s.cameraDraws, s.perspectiveDraws, s.perspectiveOutside, s.patchedDraws, s.patchedOutside);

    if (s.immersiveFrames != 0 || s.flatFrames != 0)
    {
        LOGFN("[VR] Last 5 s, headset: {} frames drawn per eye, {} on the floating screen ({} with several main cameras: split screen).",
            s.immersiveFrames, s.flatFrames, s.splitScreenFrames);
    }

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
}

void VRProcBeginPass(uint32_t cameraIndex, uint32_t modeFlags, uint32_t passFlags)
{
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

// C = P^-1 * E * P' for the camera applied (row vectors: clip' = clip * C).
// In stereo, E is the eye's transform from the camera's view space and P' the
// camera's projection with the eye's frustum; for the desktop test, E moves
// the eye along the view's x axis by the offset and P' = P.
static bool UpdateVRPatch()
{
    int32_t eye = g_vrStereo ? int32_t(g_vrEye) : -1;

    if (g_vrPatchSerial == g_vrCameraSerial && g_vrPatchEye == eye && g_vrPatchOffset == g_vrDebugEyeOffset)
        return g_vrPatchValid;

    g_vrPatchSerial = g_vrCameraSerial;
    g_vrPatchEye = eye;
    g_vrPatchOffset = g_vrDebugEyeOffset;
    g_vrPatchValid = false;

    VRMatrix projection = VRProjectionToRowVectors(g_vrCamera.projection);
    VRMatrix inverseProjection;

    if (!VRMatrixInvert(projection, inverseProjection))
        return false;

    VRMatrix eyeFromView = VRMatrixIdentity();
    VRMatrix eyeProjection = projection;

    if (eye >= 0)
    {
        eyeFromView = g_vrEyeFromView[eye];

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

    g_vrPatch = VRMatrixMultiply(VRMatrixMultiply(inverseProjection, eyeFromView), eyeProjection);
    g_vrPatchValid = true;

    return true;
}

bool VRIsStereoFrame(VRViews& views)
{
    if (!g_vrStereo || g_vrSplitScreenFrame || !g_vrViewsLatched || !g_vrViews.valid || g_vrStereoPatchedDraws == 0)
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
}

void VREndReplay()
{
    g_vrReplaying = false;
    g_vrEye = 0;
    g_vrFrameImmersive = true;
}

bool VROnDraw(const VRDrawState& state)
{
    VRStatistics& s = g_vrStatistics;
    const VRShaderInfo* info = state.vertexShader != nullptr && state.vertexShader->vr.parsed ? &state.vertexShader->vr : nullptr;
    bool usesCamera = info != nullptr && info->UsesCamera();
    bool twoD = (info != nullptr && info->twoD) || (state.pixelShader != nullptr && state.pixelShader->vr.twoD);
    bool perspective = usesCamera && IsVRPerspective(*info, state.vertexShaderConstants);
    bool inPass = g_vrPassDepth > 0;

    // The patch: perspective draws through a main camera, in its world pass
    // or after it (the render state keeps the camera). In stereo, from the
    // first one on, with the headset's views (the frame is flat without).
    bool patch = false;

    if (perspective && !twoD && g_vrCameraValid && IsVRMainCameraType(g_vrCameraType) && g_vrCamera.projectionType == 0)
    {
        if (g_vrStereo)
            patch = !g_vrSplitScreenFrame && LatchVRViews() && UpdateVRPatch();
        else if (g_vrDebugEyeOffset != 0.0f)
            patch = UpdateVRPatch();
    }

    if (patch)
        g_vrPatchShader = info;

    if (g_vrReplaying)
        return patch;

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
        return patch;

    // The frame's passes, for the detailed log.
    const char* target = GetVRResourceName(state.renderTarget);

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
        return patch;

    VRPassLog& pass = g_vrFramePasses.back();
    pass.draws++;
    pass.cameraDraws += usesCamera;
    pass.perspectiveDraws += perspective;
    pass.twoDDraws += twoD;
    pass.patchedDraws += patch;

    if (pass.camera.empty() && g_vrCameraValid)
        pass.camera = g_vrCamera.name;

    if (usesCamera && pass.firstShader.empty())
        pass.firstShader = state.vertexShader->shaderCacheEntry != nullptr ? state.vertexShader->shaderCacheEntry->filename : "?";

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

    return patch;
}

void VRPatchVertexConstants(uint32_t* constants)
{
    const VRShaderInfo* info = g_vrPatchShader;

    if (info == nullptr || !g_vrPatchValid)
        return;

    // R'_k = sum_i C[i][k] R_i, for the registers R_0..R_3 of each matrix
    // projecting through the camera.
    for (int16_t reg : { info->matWVP, info->matP, info->matVP })
    {
        if (reg < 0)
            continue;

        double source[4][4];

        for (int i = 0; i < 4; i++)
        {
            for (int j = 0; j < 4; j++)
                source[i][j] = LoadConstant(&constants[(reg + i) * 4 + j]);
        }

        for (int k = 0; k < 4; k++)
        {
            for (int j = 0; j < 4; j++)
            {
                double value = 0.0;

                for (int i = 0; i < 4; i++)
                    value += g_vrPatch.m[i][k] * source[i][j];

                StoreConstant(&constants[(reg + k) * 4 + j], float(value));
            }
        }
    }
}
