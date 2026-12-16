#pragma once

// Enable to show debug stats related to async pipeline compiles and cache misses.
//#define ASYNC_PSO_DEBUG
// Enable to store uncached pipelines and vertex declarations to "pso_caching.txt" in the game's user directory.
//#define PSO_CACHING
// Enable to also output cached pipelines to "pso_caching.txt" to get a full set.
//#define PSO_CACHING_CLEANUP

#include <plume_render_interface.h>
#include <os/logger.h>
#include <cstdint>

#define D3DCLEAR_TARGET  0x1
#define D3DCLEAR_ZBUFFER 0x10
#define D3DCLEAR_STENCIL 0x20

#define LOAD_ZSTD_TEXTURE(name) LoadTexture(decompressZstd(name, name##_uncompressed_size).get(), name##_uncompressed_size)

static inline constexpr uint32_t PITCH_ALIGNMENT = 0x100;
static inline constexpr uint32_t PLACEMENT_ALIGNMENT = 0x200;

using namespace plume;

enum class RenderTargetType
{
    FrameBuffer,
    PostEffect,
    PostEffectAfter
};

struct Video
{
    static inline uint32_t s_viewportWidth;
    static inline uint32_t s_viewportHeight;

    static inline bool s_needsResize;
    static inline bool s_needsShadowMapResize = true;

    // TODO: unspaghettify.
    static RenderDevice* GetRenderDevice();
    static void ExecuteCopyCommandList(const std::function<void(RenderCommandList*)>& function);

    static void EnqueueImGuiDraw(const std::function<void()>& in_rEvent);
    static bool CreateHostDevice(const char *sdlVideoDriver, bool graphicsApiRetry);
    static void WaitOnSwapChain();
    static void Present();
    static bool Resize(uint32_t width, uint32_t height);
    static void StartPipelinePrecompilation();
    static void WaitForGPU();
    static void ShutdownVR();
    static void ComputeViewportDimensions();
    static bool RestoreCachedRenderTarget(std::string_view name, const RenderTargetType type);
    static void BeginCpuFrame();
    static void EndCpuFrame();
};

enum class Backend
{
    VULKAN,
    D3D12,
    METAL
};

enum
{
    TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D,
    TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D_ARRAY,
    TEXTURE_DESCRIPTOR_NULL_TEXTURE_CUBE,
    TEXTURE_DESCRIPTOR_NULL_COUNT
};

struct TextureDescriptorAllocator
{
    Mutex mutex;
    uint32_t capacity = TEXTURE_DESCRIPTOR_NULL_COUNT;
    std::vector<uint32_t> freed;

    uint32_t allocate()
    {
        std::lock_guard lock(mutex);

        uint32_t value;
        if (!freed.empty())
        {
            value = freed.back();
            freed.pop_back();
        }
        else
        {
            value = capacity;
            ++capacity;
        }

        return value;
    }

    void free(uint32_t value)
    {
        assert(value != NULL);
        std::lock_guard lock(mutex);
        freed.push_back(value);
    }
};

extern TextureDescriptorAllocator g_textureDescriptorAllocator;
extern std::unique_ptr<RenderDescriptorSet> g_textureDescriptorSet;

// VR single-pass stereo (see shader_common.h), decided at device creation
// before any shader, texture or pipeline exists: every shader comes from its
// stereo variant, which reads 2D textures as arrays, and draws both eyes at
// once into targets with a layer per eye.
#ifdef MARATHON_RECOMP_OPENXR
extern bool g_vrSinglePass;
#else
inline constexpr bool g_vrSinglePass = false;
#endif

// The dimension of a view the shaders read: while single-pass stereo is on, 2D
// views are array views (of one layer or more). A texture keeps its own
// dimension (GuestBaseTexture::viewDimension) for binding.
inline RenderTextureViewDimension GetShaderViewDimension(RenderTextureViewDimension dimension)
{
    return g_vrSinglePass && dimension == RenderTextureViewDimension::TEXTURE_2D ?
        RenderTextureViewDimension::TEXTURE_2D_ARRAY : dimension;
}

// The viewports (and scissor rectangles) every pipeline takes: one per eye
// while single-pass stereo is on, the vertex shaders choosing their eye's.
inline uint32_t GetVRViewportCount()
{
    return g_vrSinglePass ? 2 : 1;
}

struct GuestSamplerState
{
    be<uint32_t> data[6];
};

struct GuestDevice
{
    be<uint64_t> dirtyFlags[7]; // 0x0 + 0x38

    be<uint32_t> setRenderStateFunctions[0x61]; // 0x38 + 0x184
    uint32_t setSamplerStateFunctions[0x14]; // 0x1BC + 0x50

    uint8_t padding20C[0x1F4]; // 0x20C + 0x1F4

    GuestSamplerState samplerStates[0x20]; // 0x400 + 0x300

    uint32_t vertexShaderFloatConstants[0x400]; // 0x700 + 0x1000
    uint32_t pixelShaderFloatConstants[0x400]; // 0x1700 + 0x1000

    be<uint32_t> vertexShaderBoolConstants[0x4]; // 0x2700 + 0x10
    be<uint32_t> pixelShaderBoolConstants[0x4]; // 0x2710 + 0x10

    uint8_t padding2720[0x5F0]; // 0x2720 + 0x5F0
    be<uint32_t> vertexDeclaration; // 0x2D10 + 0x4
    uint8_t padding2D14[0x344]; // 0x2D14 + 0x344
    struct
    {
        be<float> x;
        be<float> y;
        be<float> width;
        be<float> height;
        be<float> minZ;
        be<float> maxZ;
    } viewport; // 0x3058 + 0x18
    uint8_t padding3070[0x1F90]; // 0x3070 + 0x1F90
};

static_assert(sizeof(GuestDevice) == 0x5000);

enum class ResourceType
{
    Texture,
    VolumeTexture,
    ArrayTexture,
    VertexBuffer,
    IndexBuffer,
    RenderTarget,
    DepthStencil,
    VertexDeclaration,
    VertexShader,
    PixelShader,

    Invalid
};

struct GuestResource
{
    uint32_t unused = 0;
    be<uint32_t> refCount = 1;
    ResourceType type = ResourceType::Invalid;

    void AddRef()
    {
        std::atomic_ref atomicRef(refCount.value);

        uint32_t originalValue, incrementedValue;
        do
        {
            originalValue = refCount.value;
            incrementedValue = ByteSwap(ByteSwap(originalValue) + 1);
        } while (!atomicRef.compare_exchange_weak(originalValue, incrementedValue));
    }

    void Release()
    {
        std::atomic_ref atomicRef(refCount.value);

        uint32_t originalValue, decrementedValue;
        do
        {
            originalValue = refCount.value;
            decrementedValue = ByteSwap(ByteSwap(originalValue) - 1);
        } while (!atomicRef.compare_exchange_weak(originalValue, decrementedValue));

        // Normally we are supposed to release here, so only use this
        // function when you know you won't be the one destructing it.
    }
};

enum GuestFormat
{
    D3DFMT_A16B16G16R16F = 0x1A22AB60,
    D3DFMT_A16B16G16R16F_2 = 0x1A2201BF,
    D3DFMT_A16B16G16R16F_EXPAND = 0x1A22AB5D,
    D3DFMT_DXT1 = 0x1A200152,
    D3DFMT_DXT4 = 0x1A200154,
    D3DFMT_A8B8G8R8 = 0x1A200186,
    D3DFMT_A8R8G8B8 = 0x18280186,
    D3DFMT_LIN_A8R8G8B8 = 0x18280086,
    D3DFMT_D24FS8 = 0x1A220197,
    D3DFMT_D24S8 = 0x2D200196,
    D3DFMT_R32F = 0x2DA2ABA4,
    D3DFMT_G16R16F = 0x2D22AB9F,
    D3DFMT_G16R16F_2 = 0x2D20AB8D,
    D3DFMT_INDEX16 = 1,
    D3DFMT_INDEX32 = 6,
    D3DFMT_A8 = 0x4900102,
    D3DFMT_L8 = 0x28000102,
    D3DFMT_L8_2 = 0x28000002,
    D3DFMT_X8R8G8B8 = 0x28280086,
    D3DFMT_LE_X8R8G8B8 = 0x28280106,
    D3DFMT_UNKNOWN = 0xFFFFFFFF
};

struct GuestBaseTexture : GuestResource
{
    std::unique_ptr<RenderTexture> textureHolder;
    RenderTexture* texture = nullptr;
    std::unique_ptr<RenderTextureView> textureView;
    uint32_t width = 0;
    uint32_t height = 0;
    RenderFormat format = RenderFormat::UNKNOWN;
    uint32_t descriptorIndex = 0;
    RenderTextureLayout layout = RenderTextureLayout::UNKNOWN;

    // VR: the render script buffer it was created for, if any (video_vr.cpp),
    // and whether it is a surface or a texture made to be drawn or copied into.
    char vrName[32]{};
    bool vrTarget = false;

    // VR single-pass stereo: its layers, one per eye or one for both
    // (GetVRLayerCount). One otherwise.
    uint32_t layerCount = 1;
};

// Texture/VolumeTexture
struct GuestTexture : GuestBaseTexture
{
    uint32_t depth = 0;
    uint32_t mipLevels = 1;
    RenderTextureViewDimension viewDimension = RenderTextureViewDimension::UNKNOWN;
    void* mappedMemory = nullptr;
    ankerl::unordered_dense::map<uint32_t, std::unique_ptr<RenderFramebuffer>> framebuffers;
    std::vector<std::unique_ptr<RenderTextureView>> framebufferViews;
    std::unique_ptr<GuestTexture> patchedTexture;
    struct GuestSurface* sourceSurface = nullptr;
    ankerl::unordered_dense::set<GuestSurface*> sliceSurfaces;
};

struct GuestLockedRect
{
    be<uint32_t> pitch;
    be<uint32_t> bits;
};

struct GuestBufferDesc
{
    be<uint32_t> format;
    be<uint32_t> type;
    be<uint32_t> usage;
    be<uint32_t> pool;
    be<uint32_t> size;
    be<uint32_t> fvf;
};

// VertexBuffer/IndexBuffer
struct GuestBuffer : GuestResource
{
    std::unique_ptr<RenderBuffer> buffer;
    void* mappedMemory = nullptr;
    uint32_t dataSize = 0;
    RenderFormat format = RenderFormat::UNKNOWN;
    uint32_t guestFormat = 0;
    bool lockedReadOnly = false;
};

struct GuestSurfaceDesc
{
    be<uint32_t> format;
    be<uint32_t> type;
    be<uint32_t> usage;
    be<uint32_t> pool;
    be<uint32_t> multiSampleType;
    be<uint32_t> multiSampleQuality;
    be<uint32_t> width;
    be<uint32_t> height;
};

struct GuestSurfaceCreateParams
{
    be<uint32_t> base;
    be<uint32_t> hzBase;
    be<int32_t> colorExpBias;
};

// RenderTarget/DepthStencil
struct GuestSurface : GuestBaseTexture
{
    uint32_t guestFormat = 0;
    uint32_t multiSampleType = 0;
    RenderSampleCounts sampleCount = RenderSampleCount::COUNT_1;
    ankerl::unordered_dense::map<const RenderTexture*, std::unique_ptr<RenderFramebuffer>> framebuffers;
    ankerl::unordered_dense::map<GuestTexture*, uint32_t> destinationTextures;
    struct SurfaceVariant* variant = nullptr;
    GuestTexture* sliceTexture = nullptr;
    uint32_t slice = 0;
};

enum GuestDeclType
{
    D3DDECLTYPE_FLOAT1 = 0x2C83A4,
    D3DDECLTYPE_FLOAT2 = 0x2C23A5,
    D3DDECLTYPE_FLOAT3 = 0x2A23B9,
    D3DDECLTYPE_FLOAT4 = 0x1A23A6,
    D3DDECLTYPE_D3DCOLOR = 0x182886,
    D3DDECLTYPE_UBYTE4 = 0x1A2286,
    D3DDECLTYPE_UBYTE4_2 = 0x1A2386,
    D3DDECLTYPE_SHORT2 = 0x2C2359,
    D3DDECLTYPE_SHORT4 = 0x1A235A,
    D3DDECLTYPE_UBYTE4N = 0x1A2086,
    D3DDECLTYPE_UBYTE4N_2 = 0x1A2186,
    D3DDECLTYPE_SHORT2N = 0x2C2159,
    D3DDECLTYPE_SHORT4N = 0x1A215A,
    D3DDECLTYPE_USHORT2N = 0x2C2059,
    D3DDECLTYPE_USHORT4N = 0x1A205A,
    D3DDECLTYPE_UINT1 = 0x2C82A1,
    D3DDECLTYPE_UDEC3 = 0x2A2287,
    D3DDECLTYPE_DEC3N = 0x2A2187,
    D3DDECLTYPE_DEC3N_2 = 0x2A2190,
    D3DDECLTYPE_DEC3N_3 = 0x2A2390,
    D3DDECLTYPE_FLOAT16_2 = 0x2C235F,
    D3DDECLTYPE_FLOAT16_4 = 0x1A2360,
    D3DDECLTYPE_UNUSED = 0xFFFFFFFF
};

enum GuestDeclUsage
{
    D3DDECLUSAGE_POSITION = 0,
    D3DDECLUSAGE_BLENDWEIGHT = 1,
    D3DDECLUSAGE_BLENDINDICES = 2,
    D3DDECLUSAGE_NORMAL = 3,
    D3DDECLUSAGE_PSIZE = 4,
    D3DDECLUSAGE_TEXCOORD = 5,
    D3DDECLUSAGE_TANGENT = 6,
    D3DDECLUSAGE_BINORMAL = 7,
    D3DDECLUSAGE_TESSFACTOR = 8,
    D3DDECLUSAGE_POSITIONT = 9,
    D3DDECLUSAGE_COLOR = 10,
    D3DDECLUSAGE_FOG = 11,
    D3DDECLUSAGE_DEPTH = 12,
    D3DDECLUSAGE_SAMPLE = 13
};

struct GuestVertexElement
{
    be<uint16_t> stream;
    be<uint16_t> offset;
    be<uint32_t> type;
    uint8_t method;
    uint8_t usage;
    uint8_t usageIndex;
    uint8_t padding;
};

#define D3DDECL_END() { 255, 0, 0xFFFFFFFF, 0, 0, 0 }

struct GuestVertexDeclaration : GuestResource
{
    XXH64_hash_t hash = 0;
    std::unique_ptr<RenderInputElement[]> inputElements;
    std::unique_ptr<GuestVertexElement[]> vertexElements;
    uint32_t inputElementCount = 0;
    uint32_t vertexElementCount = 0;
    uint32_t swappedTexcoords = 0;
    uint32_t swappedNormals = 0;
    uint32_t swappedBinormals = 0;
    uint32_t swappedTangents = 0;
    uint32_t swappedBlendWeights = 0;
    bool hasR11G11B10Normal = false;
    bool vertexStreams[16]{};
    uint32_t indexVertexStream = 0;
};

// What VR needs to know of a shader, from its constant table. The game's
// shader library puts the camera matrices at fixed vertex shader registers
// (g_MatWVP c72, g_MatV c76, g_MatP c84, g_MatVP c88, ...), each matrix stored
// by column: register k gives clip component k.
struct VRShaderInfo
{
    bool parsed = false;

    // The 2D/HUD shader set (csd, csdBG, font, gindows, MaskCopyFilter), by file name.
    bool twoD = false;

    // The constant table declares a sampler (the shader reads a texture), and
    // which (bit i: s<i>).
    bool sampled = false;
    uint16_t samplers = 0;

    // Vertex shaders that place quads on the screen around a point the camera
    // projects (lensflare: the sun; balloonicon: the icons over people's
    // heads; csd3D: CSD scenes in the world, such as the enemies' gauges).
    bool lensFlare = false;
    bool balloonIcon = false;
    bool csd3D = false;

    int16_t matW = -1;
    int16_t matWV = -1;
    int16_t matWVP = -1;
    int16_t matV = -1;
    int16_t matVI = -1;
    int16_t matP = -1;
    int16_t matVP = -1;
    int16_t matShadow = -1; // g_mtxCSMViewProj
    int16_t prevView = -1; // g_mPrevView
    int16_t clipInfo = -1; // g_ClipInfo
    int16_t rtDimensions = -1; // g_RTDimensions

    // The float constant registers the constant table declares (bit i: c<i>),
    // the only ones the shader reads: XenosRecomp reads constants by their
    // names and writes the literal ones into the code. All of them without a
    // table. With [VR] VRPartialConstantUploads, VR uploads only these.
    uint64_t constantMask[4] = { ~0ull, ~0ull, ~0ull, ~0ull };

    // The shader projects through the camera (and could be given an eye's).
    bool UsesCamera() const
    {
        return matWVP >= 0 || matP >= 0 || matVP >= 0;
    }
};

// VertexShader/PixelShader
struct GuestShader : GuestResource
{
    Mutex mutex;
    std::unique_ptr<RenderShader> shader;
    struct ShaderCacheEntry* shaderCacheEntry = nullptr;
    ankerl::unordered_dense::map<uint32_t, std::unique_ptr<RenderShader>> linkedShaders;
#ifdef MARATHON_RECOMP_D3D12
    std::vector<ComPtr<IDxcBlob>> shaderBlobs;
    ComPtr<IDxcBlobEncoding> libraryBlob;
#endif
#ifdef ASYNC_PSO_DEBUG
    std::string name = "";
#endif
    VRShaderInfo vr;
};

struct GuestViewport
{
    be<uint32_t> x;
    be<uint32_t> y;
    be<uint32_t> width;
    be<uint32_t> height;
    be<float> minZ;
    be<float> maxZ;
};

struct GuestRect
{
    be<int32_t> left;
    be<int32_t> top;
    be<int32_t> right;
    be<int32_t> bottom;
};

enum GuestRenderState
{
    D3DRS_ZENABLE = 40,
    D3DRS_ZFUNC = 44,
    D3DRS_ZWRITEENABLE = 48,
    D3DRS_CULLMODE = 56,
    D3DRS_ALPHABLENDENABLE = 60,
    D3DRS_SRCBLEND = 72,
    D3DRS_DESTBLEND = 76,
    D3DRS_BLENDOP = 80,
    D3DRS_SRCBLENDALPHA = 84,
    D3DRS_DESTBLENDALPHA = 88,
    D3DRS_BLENDOPALPHA = 92,
    D3DRS_ALPHATESTENABLE = 96,
    D3DRS_ALPHAREF = 100,
    D3DRS_STENCILENABLE = 108,
    D3DRS_TWOSIDEDSTENCILMODE = 112,
    D3DRS_STENCILFAIL = 116,
    D3DRS_STENCILZFAIL = 120,
    D3DRS_STENCILPASS = 124,
    D3DRS_STENCILFUNC = 128,
    D3DRS_STENCILREF = 132,
    D3DRS_STENCILMASK = 136,
    D3DRS_STENCILWRITEMASK = 140,
    D3DRS_CCW_STENCILFAIL = 144,
    D3DRS_CCW_STENCILZFAIL = 148,
    D3DRS_CCW_STENCILPASS = 152,
    D3DRS_CCW_STENCILFUNC = 156,
    D3DRS_CLIPPLANEENABLE = 172,
    D3DRS_SCISSORTESTENABLE = 200,
    D3DRS_SLOPESCALEDEPTHBIAS = 204,
    D3DRS_DEPTHBIAS = 208,
    D3DRS_COLORWRITEENABLE = 212
};

enum GuestCullMode
{
    D3DCULL_NONE_CCW = 0,
    D3DCULL_FRONT_CCW = 1,
    D3DCULL_BACK_CCW = 2,
    D3DCULL_NONE_CW = 4,
    D3DCULL_FRONT_CW = 5,
    D3DCULL_BACK_CW = 6
};

enum GuestBlendMode
{
    D3DBLEND_ZERO = 0,
    D3DBLEND_ONE = 1,
    D3DBLEND_SRCCOLOR = 4,
    D3DBLEND_INVSRCCOLOR = 5,
    D3DBLEND_SRCALPHA = 6,
    D3DBLEND_INVSRCALPHA = 7,
    D3DBLEND_DESTCOLOR = 8,
    D3DBLEND_INVDESTCOLOR = 9,
    D3DBLEND_DESTALPHA = 10,
    D3DBLEND_INVDESTALPHA = 11
};

enum GuestBlendOp
{
    D3DBLENDOP_ADD = 0,
    D3DBLENDOP_SUBTRACT = 1,
    D3DBLENDOP_MIN = 2,
    D3DBLENDOP_MAX = 3,
    D3DBLENDOP_REVSUBTRACT = 4
};

enum GuestCmpFunc
{
    D3DCMP_NEVER = 0,
    D3DCMP_LESS = 1,
    D3DCMP_EQUAL = 2,
    D3DCMP_LESSEQUAL = 3,
    D3DCMP_GREATER = 4,
    D3DCMP_NOTEQUAL = 5,
    D3DCMP_GREATEREQUAL = 6,
    D3DCMP_ALWAYS = 7
};

enum GuestStencilOp
{
    D3DSTENCILOP_KEEP = 0,
    D3DSTENCILOP_ZERO = 1,
    D3DSTENCILOP_REPLACE = 2,
    D3DSTENCILOP_INCRSAT = 3,
    D3DSTENCILOP_DECRSAT = 4,
    D3DSTENCILOP_INVERT = 5,
    D3DSTENCILOP_INCR = 6,
    D3DSTENCILOP_DECR = 7
};

enum GuestPrimitiveType
{
    D3DPT_POINTLIST = 1,
    D3DPT_LINELIST = 2,
    D3DPT_LINESTRIP = 3,
    D3DPT_TRIANGLELIST = 4,
    D3DPT_TRIANGLEFAN = 5,
    D3DPT_TRIANGLESTRIP = 6,
    D3DPT_QUADLIST = 13
};

enum GuestTextureFilterType
{
    D3DTEXF_POINT = 0,
    D3DTEXF_LINEAR = 1,
    D3DTEXF_NONE = 2
};

enum GuestTextureAddress
{
    D3DTADDRESS_WRAP = 0,
    D3DTADDRESS_MIRROR = 1,
    D3DTADDRESS_CLAMP = 2,
    D3DTADDRESS_MIRRORONCE = 3,
    D3DTADDRESS_BORDER = 6
};

extern std::unique_ptr<GuestTexture> LoadTexture(const uint8_t* data, size_t dataSize, RenderComponentMapping componentMapping = RenderComponentMapping());

extern void VideoConfigValueChangedCallback(const class IConfigDef* config);
