#include "video.h"

#include "guest_convert.h"
#include "guest_device.h"
#include "guest_shader.h"
#include "imgui/imgui_common.h"
#include "imgui/imgui_snapshot.h"
#include "pipeline.h"
#include "render_command.h"
#include "render_resolution.h"
#include "resources.h"
#include "surface_variant.h"
#include "video_internal.h"
#include "video_vr.h"

#include <Marathon.h>
#include <app.h>
#include <bit>
#include <cpu/guest_thread.h>
#include <cstdint>
#include <hid/peripheral/keyboard.h>
#include <hid/peripheral/mouse.h>
#include <hid/hid.h>
#include <kernel/function.h>
#include <kernel/heap.h>
#include <kernel/memory.h>
#include <kernel/xdbf.h>
#include <os/process.h>
#include <patches/aspect_ratio_patches.h>
#include <patches/csd_modifier_manager.h>
#include <plume_render_interface.h>
#include <ranges>
#include <shader/shader_cache.h>
#include <ui/achievement_menu.h>
#include <ui/achievement_overlay.h>
#include <ui/black_bar.h>
#include <ui/button_window.h>
#include <ui/fader.h>
#include <ui/game_window.h>
#include <ui/imgui_utils.h>
#include <ui/installer_wizard.h>
#include <ui/message_window.h>
#include <ui/options_menu.h>
#include <user/config.h>
#include <utils/host_thread.h>
#include <xr/xr.h>
#include <xxHashMap.h>

#if defined(ASYNC_PSO_DEBUG) || defined(PSO_CACHING)
#include <user/paths.h>
#include <magic_enum/magic_enum.hpp>
#endif

#define MARATHON_RECOMP
#include "../../tools/XenosRecomp/XenosRecomp/shader_common.h"
#include "gpu/shader/shaders.h"

#ifdef _WIN32
extern "C"
{
    __declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace plume
{
#ifdef MARATHON_RECOMP_D3D12
    extern std::unique_ptr<RenderInterface> CreateD3D12Interface();
#endif
#ifdef MARATHON_RECOMP_METAL
extern std::unique_ptr<RenderInterface> CreateMetalInterface();
#endif
    extern std::unique_ptr<RenderInterface> CreateVulkanInterface();
}

using namespace plume;

struct UploadAllocation
{
    const RenderBuffer* buffer;
    uint64_t offset;
    uint8_t* memory;
    uint64_t deviceAddress;
};

struct SharedConstants
{
    uint32_t texture2DIndices[16]{};
    uint32_t texture2DArrayIndices[16]{};
    uint32_t textureCubeIndices[16]{};
    uint32_t samplerIndices[16]{};
    uint32_t booleans{};
    uint32_t swappedTexcoords{};
    uint32_t swappedNormals{};
    uint32_t swappedBinormals{};
    uint32_t swappedTangents{};
    uint32_t swappedBlendWeights{};
    float halfPixelOffsetX{};
    float halfPixelOffsetY{};
    float clipPlane[4]{};
    bool clipPlaneEnabled{};
    float alphaThreshold{};
    uint32_t conditionalSurveyIndex{};
    uint32_t conditionalRenderingIndex{};
#ifdef MARATHON_RECOMP_OPENXR
    // VR single-pass stereo (shader_common.h): the eye mode, and each eye's
    // clip plane.
    uint32_t vrEyeMode{};
    uint32_t vrPadding[3]{};
    float vrClipPlanes[2][4]{};
#endif
};

#ifdef MARATHON_RECOMP_OPENXR
static_assert(offsetof(SharedConstants, vrEyeMode) == 320);
static_assert(offsetof(SharedConstants, vrClipPlanes) == 336);
#endif

// Depth bias values here are only used when the render device has 
// dynamic depth bias capability enabled. Otherwise, they get unused
// and the values get assigned in the pipeline state instead.

static GuestSurface* g_renderTarget;
static GuestSurface* g_depthStencil;
static RenderFramebuffer* g_framebuffer;
static RenderViewport g_viewport(0.0f, 0.0f, 1280.0f, 720.0f);
static PipelineState g_pipelineState;
static int32_t g_depthBias;
static float g_slopeScaledDepthBias;
static uint32_t g_vertexShaderConstants[0x400];
static uint32_t g_pixelShaderConstants[0x380];
static SharedConstants g_sharedConstants;
static GuestTexture* g_textures[16];
static RenderSamplerDesc g_samplerDescs[16];
static bool g_scissorTestEnable = false;
static RenderRect g_scissorRect;
static RenderVertexBufferView g_vertexBufferViews[16];
static RenderInputSlot g_inputSlots[16];
static RenderIndexBufferView g_indexBufferView({}, 0, RenderFormat::R16_UINT);

struct DirtyStates
{
    bool renderTargetAndDepthStencil;
    bool viewport;
    bool pipelineState;
    bool depthBias;
    bool sharedConstants;
    bool scissorRect;
    bool vertexShaderConstants;
    uint8_t vertexStreamFirst;
    uint8_t vertexStreamLast;
    bool indices;
    bool pixelShaderConstants;

    DirtyStates(bool value)
        : renderTargetAndDepthStencil(value)
        , viewport(value)
        , pipelineState(value)
        , depthBias(value)
        , sharedConstants(value)
        , scissorRect(value)
        , vertexShaderConstants(value)
        , vertexStreamFirst(value ? 0 : 255)
        , vertexStreamLast(value ? 15 : 0)
        , indices(value)
        , pixelShaderConstants(value)
    {
    }
};

static DirtyStates g_dirtyStates(true);

template<typename T>
static void SetDirtyValue(bool& dirtyState, T& dest, const T& src)
{
    if (dest != src)
    {
        dest = src;
        dirtyState = true;
    }
}

static constexpr size_t PROFILER_VALUE_COUNT = 256;
static size_t g_profilerValueIndex;

struct Profiler
{
    std::atomic<double> value;
    double values[PROFILER_VALUE_COUNT];
    std::chrono::steady_clock::time_point start;
    std::chrono::steady_clock::time_point pause;

    void Begin()
    {
        start = std::chrono::steady_clock::now();
    }

    void End()
    {
        value = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    void Pause()
    {
        pause = std::chrono::steady_clock::now();
    }

    void Resume()
    {
        start += std::chrono::steady_clock::now() - pause;
    }

    void Set(double v)
    {
        value = v;
    }

    void Reset()
    {
        End();
        Begin();
    }

    double UpdateAndReturnAverage()
    {
        values[g_profilerValueIndex] = value;
        return std::accumulate(values, values + PROFILER_VALUE_COUNT, 0.0) / PROFILER_VALUE_COUNT;
    }
};

static double g_applicationValues[PROFILER_VALUE_COUNT];
static Profiler g_cpuFrameProfiler;
static Profiler g_gpuFrameProfiler;
static Profiler g_presentProfiler;
static Profiler g_frameFenceProfiler;
static Profiler g_presentWaitProfiler;
static Profiler g_swapChainAcquireProfiler;
static Profiler g_executeWaitProfiler;

// VR timings ([VR] VRDiagnostics): the render thread's for the frame it
// submitted last, written before the game thread's wait for the submission
// (g_executedCommandList) ends and read after it, in Video::Present.
static std::chrono::steady_clock::time_point g_renderFrameStart;
static std::chrono::steady_clock::time_point g_renderBatchStart;
static double g_renderBusyMs;
static double g_renderReplayMs;
static double g_renderConstantUploadMs;
static double g_renderConstantUploadKB;
static VRFrameTimings g_renderFrameTimings;

static double GetMillisecondsSince(std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end)
{
    return std::chrono::duration<double, std::milli>(end - start).count();
}

static bool g_profilerVisible;
static bool g_profilerWasToggled;

#if defined(MARATHON_RECOMP_D3D12) || defined(MARATHON_RECOMP_METAL)
Backend g_backend;
#endif

static bool g_triangleStripWorkaround = false;
static bool g_hardwareDepthResolve = false;

static std::unique_ptr<RenderInterface> g_interface;
static std::unique_ptr<RenderDevice> g_device;

static RenderDeviceCapabilities g_capabilities;

static constexpr size_t NUM_FRAMES = 2;
static constexpr size_t NUM_QUERIES = 2;

static uint32_t g_frame = 0;
static uint32_t g_nextFrame = 1;
static uint32_t g_renderFrame = 0;

static std::unique_ptr<RenderCommandQueue> g_queue;
static std::unique_ptr<RenderCommandList> g_commandLists[NUM_FRAMES];
static std::unique_ptr<RenderCommandFence> g_commandFences[NUM_FRAMES];
static std::unique_ptr<RenderQueryPool> g_queryPools[NUM_FRAMES];
static bool g_commandListStates[NUM_FRAMES];

static std::unique_ptr<RenderCommandList> g_waitCommandList;
static std::unique_ptr<RenderCommandFence> g_waitCommandFence;

static Mutex g_copyMutex;
static std::unique_ptr<RenderCommandQueue> g_copyQueue;
static std::unique_ptr<RenderCommandList> g_copyCommandList;
static std::unique_ptr<RenderCommandFence> g_copyCommandFence;

static Mutex g_discardMutex;
static std::unique_ptr<RenderCommandList> g_discardCommandList;
static std::unique_ptr<RenderCommandFence> g_discardCommandFence;

static std::unique_ptr<RenderSwapChain> g_swapChain;
static bool g_swapChainValid;

static constexpr RenderFormat BACKBUFFER_FORMAT = RenderFormat::B8G8R8A8_UNORM;

static std::unique_ptr<RenderCommandSemaphore> g_acquireSemaphores[NUM_FRAMES];
static std::vector<std::unique_ptr<RenderCommandSemaphore>> g_renderSemaphores;
static uint32_t g_backBufferIndex;
static std::unique_ptr<GuestSurface> g_backBufferHolder;
static GuestSurface* g_backBuffer;

static std::unique_ptr<RenderTexture> g_intermediaryBackBufferTexture;
static std::unique_ptr<RenderTextureView> g_intermediaryBackBufferTextureView; // Single-pass stereo.
static uint32_t g_intermediaryBackBufferTextureWidth;
static uint32_t g_intermediaryBackBufferTextureHeight;
static uint32_t g_intermediaryBackBufferTextureDescriptorIndex;

static std::unique_ptr<RenderPipeline> g_gammaCorrectionPipeline;

// VR: the gamma-corrected picture, stretched to the headset images' size and in
// the format the OpenXR swapchains can be copied from. Copied into the headset's
// image and scaled into the window.
static std::unique_ptr<RenderTexture> g_vrOutputTexture;
static std::unique_ptr<RenderTextureView> g_vrOutputTextureView; // Single-pass stereo.
static std::unique_ptr<RenderFramebuffer> g_vrOutputFramebuffer;
static uint32_t g_vrOutputTextureWidth;
static uint32_t g_vrOutputTextureHeight;
static uint32_t g_vrOutputTextureDescriptorIndex;
static std::unique_ptr<RenderPipeline> g_vrOutputPipeline;
static std::unique_ptr<RenderPipeline> g_vrMirrorPipeline;

// The headset images acquired for the frame being presented. Written by the
// presenting thread before it enqueues ExecuteCommandList, read by the render thread.
static VRImages g_vrImages;

// How the render thread drew the frame for the headset. Written by the render
// thread before it signals g_executedCommandList, read by the presenting thread after.
static VRFrameResult g_vrFrameResult;

// VR stereo: the frame's commands are recorded as the render thread runs them,
// drawing the left eye, then run again from the state the frame began in for
// the right eye (ExecuteVROutput). Render thread only.
static bool g_vrRecording;
static std::vector<RenderCommand> g_vrRecordedCommands;

// VR: the draw being made (VRDrawDecision): for each eye it reaches, the patch
// of its vertex constants and the transform of its DrawPrimitiveUP vertices.
// The constants bound were patched, or are a block per eye (so the next draw
// must upload its own).
static VRDrawDecision g_vrDraw;
static bool g_vrPatchedConstantsBound;

// VR: the same for the clip plane (in the shared constants), when enabled.
static bool g_vrPatchClipPlane;
static bool g_vrPatchedClipPlaneBound;

// VR single-pass stereo: the draw being made uploads a block of vertex
// constants per eye, each patched for its eye (VR_STEREO_SHARED_VERTEX_CONSTANTS
// unset), instead of one for both.
static bool g_vrConstantBlockPerEye;

// VR, with [VR] VRPartialConstantUploads (off by default): the draws upload
// only the float constant registers their shaders declare
// (VRShaderInfo::constantMask), in VR and in the desktop tests of its
// renderer; and the registers the last uploads hold, so that a shader reading
// others gets a new upload. Render thread only.
static bool g_vrPartialConstantUploads;
static uint64_t g_vrUploadedVertexConstants[4];
static uint64_t g_vrUploadedPixelConstants[4];

static constexpr uint64_t VR_ALL_CONSTANT_REGISTERS[4] = { ~0ull, ~0ull, ~0ull, ~0ull };

static const uint64_t* GetVRConstantMask(const GuestShader* shader)
{
    return (g_vrPartialConstantUploads && shader != nullptr) ? shader->vr.constantMask : VR_ALL_CONSTANT_REGISTERS;
}

static bool IsVRConstantSubset(const uint64_t* mask, const uint64_t* uploaded)
{
    return ((mask[0] & ~uploaded[0]) | (mask[1] & ~uploaded[1]) | (mask[2] & ~uploaded[2]) | (mask[3] & ~uploaded[3])) == 0;
}

// Copies the registers of the mask below registerCount, byte-swapped or not,
// a run of consecutive registers at a time.
template<bool TByteSwap>
static void CopyShaderConstants(uint32_t* destination, const uint32_t* source, const uint64_t* mask, uint32_t registerCount)
{
    uint32_t first = 0;

    while (first < registerCount)
    {
        uint64_t bits = mask[first / 64] >> (first % 64);

        if (bits == 0)
        {
            first = (first / 64 + 1) * 64;
            continue;
        }

        first += std::countr_zero(bits);
        if (first >= registerCount)
            break;

        uint32_t end = std::min(registerCount, first + uint32_t(std::countr_one(mask[first / 64] >> (first % 64))));

        if constexpr (TByteSwap)
        {
            for (uint32_t i = first * 4; i < end * 4; i++)
                destination[i] = ByteSwap(source[i]);
        }
        else
        {
            memcpy(destination + first * 4, source + first * 4, (end - first) * 4 * sizeof(uint32_t));
        }

        first = end;
    }
}

// The kilobytes of the registers of the mask below registerCount, for the
// timings' log.
static double GetShaderConstantKB(const uint64_t* mask, uint32_t registerCount)
{
    uint32_t count = 0;

    for (uint32_t word = 0; word * 64 < registerCount; word++)
    {
        uint32_t bits = std::min(64u, registerCount - word * 64);
        count += std::popcount(bits == 64 ? mask[word] : mask[word] & ((1ull << bits) - 1));
    }

    return count * 4 * sizeof(uint32_t) / 1024.0;
}

// VR: the HUD panel's texture (see VRDrawRoute in video_vr.h). In frames drawn
// per eye, the game's 2D and ImGui are drawn into it once, premultiplied by
// their coverage, and it goes to the headset as a panel over the eyes
// (OutputVRImage into the screen image). Flat frames, and [VR] VRDebugReplay's
// desktop test, lay it back over the back buffer (CompositeVRHud). The size
// and format of the back buffer. Render thread only.
static std::unique_ptr<GuestSurface> g_vrHudSurface;
static bool g_vrHudUsed; // Cleared and drawn into this frame.
static std::unique_ptr<RenderPipeline> g_vrHudOutputPipeline;
static std::unique_ptr<RenderPipeline> g_vrHudCompositePipeline;
static std::unique_ptr<RenderPipeline> g_imHudAdditivePipeline;

std::unique_ptr<RenderDescriptorSet> g_textureDescriptorSet;
static std::unique_ptr<RenderDescriptorSet> g_samplerDescriptorSet;

#ifdef MARATHON_RECOMP_OPENXR
bool g_vrSinglePass;
#endif

// Puts a host texture the shaders read into the descriptor set: through an
// array view while single-pass stereo is on (GetShaderViewDimension), which
// lives in view.
static void SetHostTextureDescriptor(uint32_t descriptorIndex, RenderTexture* texture, RenderFormat format, std::unique_ptr<RenderTextureView>& view)
{
    view.reset();

    if (g_vrSinglePass)
    {
        RenderTextureViewDesc viewDesc;
        viewDesc.format = format;
        viewDesc.dimension = GetShaderViewDimension(RenderTextureViewDimension::TEXTURE_2D);
        viewDesc.mipLevels = 1;
        view = texture->createTextureView(viewDesc);
    }

    g_textureDescriptorSet->setTexture(descriptorIndex, texture, RenderTextureLayout::SHADER_READ, view.get());
}

// The viewport and scissor of a host draw: in single-pass stereo, one per eye
// (every pipeline has two), both the same.
static void SetHostViewport(RenderCommandList* commandList, const RenderViewport& viewport)
{
    const RenderViewport viewports[] = { viewport, viewport };
    commandList->setViewports(viewports, GetVRViewportCount());
}

static void SetHostScissor(RenderCommandList* commandList, const RenderRect& scissorRect)
{
    const RenderRect scissorRects[] = { scissorRect, scissorRect };
    commandList->setScissors(scissorRects, GetVRViewportCount());
}

// A host pipeline: in single-pass stereo, with a viewport per eye.
static std::unique_ptr<RenderPipeline> CreateHostPipeline(RenderGraphicsPipelineDesc desc)
{
    desc.viewportCount = GetVRViewportCount();
    return g_device->createGraphicsPipeline(desc);
}

// The instances of a host draw into a target of this many layers: in
// single-pass stereo, one per layer (the host shaders draw instance i into
// layer i, and read their source's layer i or its last).
static uint32_t GetVRHostInstanceCount(uint32_t layerCount)
{
    return g_vrSinglePass ? std::clamp(layerCount, 1u, 2u) : 1;
}

// The layers a surface's draws go into: its texture's, or one for an array
// texture's slice.
static uint32_t GetVRSurfaceLayerCount(const GuestSurface* surface)
{
    return surface->sliceTexture != nullptr ? 1 : surface->layerCount;
}

static std::unique_ptr<RenderBuffer> g_conditionalSurveyBuffer;
static std::unique_ptr<RenderDescriptorSet> g_conditionalSurveyDescriptorSet;

static std::unique_ptr<RenderTexture> g_blankTextures[TEXTURE_DESCRIPTOR_NULL_COUNT];
static std::unique_ptr<RenderTextureView> g_blankTextureViews[TEXTURE_DESCRIPTOR_NULL_COUNT];

TextureDescriptorAllocator g_textureDescriptorAllocator;

std::unique_ptr<RenderPipelineLayout> g_pipelineLayout;
static xxHashMap<std::unique_ptr<RenderPipeline>> g_pipelines;

#ifdef ASYNC_PSO_DEBUG
static std::atomic<uint32_t> g_pipelinesCreatedInRenderThread;
static std::atomic<uint32_t> g_pipelinesCreatedAsynchronously;
static std::atomic<uint32_t> g_pipelinesDropped;
static std::string g_pipelineDebugText;
static Mutex g_debugMutex;
#endif

uint32_t g_mainThreadId = HostThread::GetCurrentID();

static xxHashMap<std::pair<uint32_t, std::unique_ptr<RenderSampler>>> g_samplerStates;

struct UploadBuffer
{
    static constexpr size_t SIZE = 16 * 1024 * 1024;

    std::unique_ptr<RenderBuffer> buffer;
    uint8_t* memory = nullptr;
    uint64_t deviceAddress = 0;
};

struct UploadAllocator
{
    std::vector<UploadBuffer> buffers;
    uint32_t index = 0;
    uint32_t offset = 0;

    UploadAllocation allocate(uint32_t size, uint32_t alignment)
    {
        assert(size <= UploadBuffer::SIZE);

        offset = (offset + alignment - 1) & ~(alignment - 1);

        if (offset + size > UploadBuffer::SIZE)
        {
            ++index;
            offset = 0;
        }

        if (buffers.size() <= index)
            buffers.resize(index + 1);

        auto& buffer = buffers[index];
        if (buffer.buffer == nullptr)
        {
            buffer.buffer = g_device->createBuffer(RenderBufferDesc::UploadBuffer(UploadBuffer::SIZE, RenderBufferFlag::CONSTANT | RenderBufferFlag::VERTEX | RenderBufferFlag::INDEX | RenderBufferFlag::DEVICE_ADDRESSABLE));
            buffer.memory = static_cast<uint8_t*>(buffer.buffer->map());
            buffer.deviceAddress = buffer.buffer->getDeviceAddress();
        }
        
        auto ref = buffer.buffer->at(offset);
        offset += size;

        return { ref.ref, ref.offset, buffer.memory + ref.offset, buffer.deviceAddress + ref.offset };
    }

    template<bool TByteSwap, typename T>
    UploadAllocation allocate(const T* memory, uint32_t size, uint32_t alignment)
    {
        auto result = allocate(size, alignment);

        if constexpr (TByteSwap)
        {
            auto destination = reinterpret_cast<T*>(result.memory);

            for (size_t i = 0; i < size; i += sizeof(T))
            {
                *destination = ByteSwap(*memory);
                ++destination;
                ++memory;
            }
        }
        else
        {
            memcpy(result.memory, memory, size);
        }

        return result;
    }

    void reset()
    {
        index = 0;
        offset = 0;
    }
};

static UploadAllocator g_uploadAllocators[NUM_FRAMES];

static std::vector<GuestResource*> g_tempResources[NUM_FRAMES];
static std::vector<std::unique_ptr<RenderBuffer>> g_tempBuffers[NUM_FRAMES];

template<GuestPrimitiveType PrimitiveType>
struct PrimitiveIndexData
{
    std::vector<uint16_t> indexData;
    RenderBufferReference indexBuffer;
    uint32_t currentIndexCount = 0;

    uint32_t prepare(uint32_t guestPrimCount)
    {
        uint32_t primCount;
        uint32_t indexCountPerPrimitive;

        switch (PrimitiveType)
        {
        case D3DPT_TRIANGLEFAN:
            primCount = guestPrimCount - 2;
            indexCountPerPrimitive = 3; 
            break;
        case D3DPT_QUADLIST:
            primCount = guestPrimCount / 4;
            indexCountPerPrimitive = 6;
            break;
        default:
            assert(false && "Unknown primitive type.");
            break;
        }

        uint32_t indexCount = primCount * indexCountPerPrimitive;

        if (indexData.size() < indexCount)
        {
            const size_t oldPrimCount = indexData.size() / indexCountPerPrimitive;
            indexData.resize(indexCount);

            for (size_t i = oldPrimCount; i < primCount; i++)
            {
                switch (PrimitiveType)
                {
                case D3DPT_TRIANGLEFAN:
                {
                    indexData[i * 3 + 0] = 0;
                    indexData[i * 3 + 1] = static_cast<uint16_t>(i + 1);
                    indexData[i * 3 + 2] = static_cast<uint16_t>(i + 2);
                    break;
                }
                case D3DPT_QUADLIST:
                {
                    indexData[i * 6 + 0] = static_cast<uint16_t>(i * 4 + 0);
                    indexData[i * 6 + 1] = static_cast<uint16_t>(i * 4 + 1);
                    indexData[i * 6 + 2] = static_cast<uint16_t>(i * 4 + 2);

                    indexData[i * 6 + 3] = static_cast<uint16_t>(i * 4 + 0);
                    indexData[i * 6 + 4] = static_cast<uint16_t>(i * 4 + 2);
                    indexData[i * 6 + 5] = static_cast<uint16_t>(i * 4 + 3);
                    break;
                }
                default:
                    assert(false && "Unknown primitive type.");
                    break;
                }
            }
        }

        if (indexBuffer == nullptr || currentIndexCount < indexCount)
        {
            auto allocation = g_uploadAllocators[g_frame].allocate<false>(indexData.data(), indexCount * 2, 2);
            indexBuffer = allocation.buffer->at(allocation.offset);
            currentIndexCount = indexCount;
        }

        SetDirtyValue(g_dirtyStates.indices, g_indexBufferView.buffer, indexBuffer);
        SetDirtyValue(g_dirtyStates.indices, g_indexBufferView.size, indexCount * 2);
        SetDirtyValue(g_dirtyStates.indices, g_indexBufferView.format, RenderFormat::R16_UINT);

        return indexCount;
    }

    void reset()
    {
        indexBuffer = {};
        currentIndexCount = 0;
    }
};

static PrimitiveIndexData<D3DPT_TRIANGLEFAN> g_triangleFanIndexData;
static PrimitiveIndexData<D3DPT_QUADLIST> g_quadIndexData;

static ankerl::unordered_dense::set<GuestSurface*> g_pendingSurfaceCopies;
static ankerl::unordered_dense::set<GuestSurface*> g_pendingResolves;

static bool CanRenderToSlice(const GuestSurface* surface, const GuestTexture* texture)
{
    // Single-pass stereo: a surface with a layer per eye keeps them.
    return texture->type == ResourceType::ArrayTexture &&
        surface->layerCount == 1 &&
        RenderFormatIsDepth(surface->format) &&
        surface->sampleCount == RenderSampleCount::COUNT_1 &&
        surface->format == texture->format &&
        surface->width == texture->width &&
        surface->height == texture->height;
}

static void SetSliceRedirect(GuestSurface* surface, GuestTexture* texture, uint32_t slice)
{
    surface->sliceTexture = texture;
    surface->slice = slice;
    surface->texture = texture->texture;
    texture->sliceSurfaces.emplace(surface);
}

static void ClearSliceRedirect(GuestSurface* surface)
{
    surface->sliceTexture = nullptr;
    surface->texture = surface->variant != nullptr ? surface->variant->textureHolder.get() : surface->textureHolder.get();
    g_dirtyStates.renderTargetAndDepthStencil = true;
}

static void DestructTempResources()
{
    for (auto resource : g_tempResources[g_frame])
    {
        switch (resource->type)
        {
        case ResourceType::Texture:
        case ResourceType::VolumeTexture:
        case ResourceType::ArrayTexture:
        {
            const auto texture = reinterpret_cast<GuestTexture*>(resource);

            if (texture->sourceSurface != nullptr)
                texture->sourceSurface->destinationTextures.erase(texture);

            for (const auto surface : texture->sliceSurfaces)
                ClearSliceRedirect(surface);

            if (texture->mappedMemory != nullptr) {
                g_userHeap.Free(texture->mappedMemory);
            }

            g_textureDescriptorSet->setTexture(texture->descriptorIndex, nullptr, {});
            g_textureDescriptorAllocator.free(texture->descriptorIndex);

            if (texture->patchedTexture != nullptr)
            {
                g_textureDescriptorSet->setTexture(texture->patchedTexture->descriptorIndex, nullptr, {});
                g_textureDescriptorAllocator.free(texture->patchedTexture->descriptorIndex);
            }

            texture->~GuestTexture();
            break;
        }

        case ResourceType::VertexBuffer:
        case ResourceType::IndexBuffer:
        {
            const auto buffer = reinterpret_cast<GuestBuffer*>(resource);

            if (buffer->mappedMemory != nullptr)
                g_userHeap.Free(buffer->mappedMemory);

            buffer->~GuestBuffer();
            break;
        }

        case ResourceType::RenderTarget:
        case ResourceType::DepthStencil:
        {
            const auto surface = reinterpret_cast<GuestSurface*>(resource);

            g_pendingSurfaceCopies.erase(surface);
            g_pendingResolves.erase(surface);

            if (g_renderTarget == surface)
            {
                g_renderTarget = nullptr;
                g_dirtyStates.renderTargetAndDepthStencil = true;
            }

            if (g_depthStencil == surface)
            {
                g_depthStencil = nullptr;
                g_dirtyStates.renderTargetAndDepthStencil = true;
            }

            for (const auto &texture : surface->destinationTextures | std::views::keys)
                texture->sourceSurface = nullptr;

            if (surface->sliceTexture != nullptr)
                surface->sliceTexture->sliceSurfaces.erase(surface);

            if (surface->variant != nullptr)
            {
                if (ReleaseSurfaceVariant(surface->variant))
                    g_framebuffer = nullptr;
            }
            else if (surface->descriptorIndex != NULL)
            {
                g_textureDescriptorSet->setTexture(surface->descriptorIndex, nullptr, {});
                g_textureDescriptorAllocator.free(surface->descriptorIndex);
            }

            surface->~GuestSurface();
            break;
        }

        case ResourceType::VertexDeclaration:
            reinterpret_cast<GuestVertexDeclaration*>(resource)->~GuestVertexDeclaration();
            break;

        case ResourceType::VertexShader:
        case ResourceType::PixelShader:
        {
            reinterpret_cast<GuestShader*>(resource)->~GuestShader();
            break;
        }
        }

        g_userHeap.Free(resource);
    }

    g_tempResources[g_frame].clear();
    g_tempBuffers[g_frame].clear();
}

static std::atomic<bool> g_readyForCommands{};

void App_AcquireD3DThread()
{
    // Guard against thread ownership changes when between command lists.
    g_readyForCommands.wait(false);
}

static ankerl::unordered_dense::map<RenderTexture*, RenderTextureLayout> g_barrierMap;

static RenderTextureLayout& GetLayoutRef(GuestBaseTexture* texture)
{
    if (texture->type == ResourceType::RenderTarget || texture->type == ResourceType::DepthStencil)
    {
        const auto surface = reinterpret_cast<GuestSurface*>(texture);
        if (surface->sliceTexture != nullptr)
            return surface->sliceTexture->layout;

        if (surface->variant != nullptr && surface->texture == surface->variant->textureHolder.get())
            return surface->variant->layout;
    }

    return texture->layout;
}

static void AddBarrier(GuestBaseTexture* texture, RenderTextureLayout layout)
{
    if (texture != nullptr)
    {
        auto& layoutRef = GetLayoutRef(texture);
        if (layoutRef != layout)
        {
            g_barrierMap[texture->texture] = layout;
            layoutRef = layout;
        }
    }
}

static std::vector<RenderTextureBarrier> g_barriers;

static void FlushBarriers()
{
    if (!g_barrierMap.empty())
    {
        for (auto& [texture, layout] : g_barrierMap)
            g_barriers.emplace_back(texture, layout);

        g_commandLists[g_frame]->barriers(RenderBarrierStage::GRAPHICS | RenderBarrierStage::COPY, g_barriers);

        g_barrierMap.clear();
        g_barriers.clear();
    }
}

moodycamel::BlockingConcurrentQueue<RenderCommand> g_renderQueue;

static void SetRenderStateUnimplemented(GuestDevice* device, uint32_t value)
{
    LOGF_WARNING("{:x}\n", value);
}

static void SetAlphaTestMode(bool enable)
{
    uint32_t specConstants = 0;
    bool enableAlphaToCoverage = false;

    if (enable)
    {
        enableAlphaToCoverage = Config::TransparencyAntiAliasing && g_renderTarget != nullptr && g_renderTarget->sampleCount != RenderSampleCount::COUNT_1;

        if (enableAlphaToCoverage)
            specConstants = SPEC_CONSTANT_ALPHA_TO_COVERAGE;
        else
            specConstants = SPEC_CONSTANT_ALPHA_TEST;
    }

    specConstants |= (g_pipelineState.specConstants & ~(SPEC_CONSTANT_ALPHA_TEST | SPEC_CONSTANT_ALPHA_TO_COVERAGE));

    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.enableAlphaToCoverage, enableAlphaToCoverage);
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.specConstants, specConstants);
}

static void ProcRenderCommand(const RenderCommands::SetRenderState& args)
{
    uint32_t value = args.value;

    switch (args.type)
    {
    case D3DRS_ZENABLE:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.zEnable, value != 0);
        g_dirtyStates.renderTargetAndDepthStencil |= g_dirtyStates.pipelineState;
        break;
    }
    case D3DRS_ZWRITEENABLE:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.zWriteEnable, value != 0);
        break;
    }
    case D3DRS_STENCILENABLE:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilEnable, value != 0);
        g_dirtyStates.renderTargetAndDepthStencil |= g_dirtyStates.pipelineState;
        break;
    }
    case D3DRS_TWOSIDEDSTENCILMODE:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilTwoSided, value != 0);
        break;
    }
    case D3DRS_ALPHATESTENABLE:
    {
        SetAlphaTestMode(value != 0);
        break;
    }
    case D3DRS_SRCBLEND:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.srcBlend, ConvertBlendMode(value));
        break;
    }
    case D3DRS_DESTBLEND:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.destBlend, ConvertBlendMode(value));
        break;
    }
    case D3DRS_CULLMODE:
    {
        RenderCullMode cullMode;

        switch (value) {
        case D3DCULL_NONE_CCW:
        case D3DCULL_NONE_CW:
            cullMode = RenderCullMode::NONE;
            break;
        case D3DCULL_FRONT_CCW:
        case D3DCULL_FRONT_CW:
            cullMode = RenderCullMode::FRONT;
            break;
        case D3DCULL_BACK_CCW:
        case D3DCULL_BACK_CW:
            cullMode = RenderCullMode::BACK;
            break;
        default:
            assert(false && "Invalid cull mode");
            cullMode = RenderCullMode::NONE;
            break;
        }

        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.cullMode, cullMode);
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.frontFace, value < D3DCULL_NONE_CW ? RenderFrontFace::COUNTER_CLOCKWISE : RenderFrontFace::CLOCKWISE);
        break;
    }
    case D3DRS_ZFUNC:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.zFunc, ConvertCompareFunc(value));
        break;
    }
    case D3DRS_STENCILFUNC:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilFunc, ConvertCompareFunc(value));
        break;
    }
    case D3DRS_STENCILFAIL:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilFail, ConvertStencilOp(value));
        break;
    }
    case D3DRS_STENCILZFAIL:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilZFail, ConvertStencilOp(value));
        break;
    }
    case D3DRS_STENCILPASS:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilPass, ConvertStencilOp(value));
        break;
    }
    case D3DRS_CCW_STENCILFUNC:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilFuncCCW, ConvertCompareFunc(value));
        break;
    }
    case D3DRS_CCW_STENCILFAIL:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilFailCCW, ConvertStencilOp(value));
        break;
    }
    case D3DRS_CCW_STENCILZFAIL:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilZFailCCW, ConvertStencilOp(value));
        break;
    }
    case D3DRS_CCW_STENCILPASS:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilPassCCW, ConvertStencilOp(value));
        break;
    }
    case D3DRS_STENCILREF:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilRef, value);
        break;
    }
    case D3DRS_STENCILMASK:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilMask, value);
        break;
    }
    case D3DRS_STENCILWRITEMASK:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.stencilWriteMask, value);
        break;
    }
    case D3DRS_ALPHAREF:
    {
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.alphaThreshold, static_cast<float>(value) / 256.0f);
        break;
    }
    case D3DRS_ALPHABLENDENABLE:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.alphaBlendEnable, value != 0);
        break;
    }
    case D3DRS_BLENDOP:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.blendOp, ConvertBlendOp(value));
        break;
    }
    case D3DRS_SCISSORTESTENABLE:
    {
        // HACK: Ignore scissor test on depth-only draws to allow CSM:3 to properly scale
        if (g_pipelineState.depthStencilFormat == RenderFormat::UNKNOWN || g_pipelineState.renderTargetFormat != RenderFormat::UNKNOWN)
            SetDirtyValue(g_dirtyStates.scissorRect, g_scissorTestEnable, value != 0);
        break;
    }
    case D3DRS_SLOPESCALEDEPTHBIAS:
    {
        if (g_capabilities.dynamicDepthBias)
            SetDirtyValue(g_dirtyStates.depthBias, g_slopeScaledDepthBias, *reinterpret_cast<float*>(&value));
        else
            SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.slopeScaledDepthBias, *reinterpret_cast<float*>(&value));

        break;
    }
    case D3DRS_DEPTHBIAS:
    {
        if (g_capabilities.dynamicDepthBias)
            SetDirtyValue(g_dirtyStates.depthBias, g_depthBias, static_cast<int32_t>(*reinterpret_cast<float *>(&value) * (1 << 24)));
        else
            SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.depthBias, static_cast<int32_t>(*reinterpret_cast<float *>(&value) * (1 << 24)));

        break;
    }
    case D3DRS_SRCBLENDALPHA:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.srcBlendAlpha, ConvertBlendMode(value));
        break;
    }
    case D3DRS_DESTBLENDALPHA:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.destBlendAlpha, ConvertBlendMode(value));
        break;
    }
    case D3DRS_BLENDOPALPHA:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.blendOpAlpha, ConvertBlendOp(value));
        break;
    }
    case D3DRS_COLORWRITEENABLE:
    {
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.colorWriteEnable, value);
        g_dirtyStates.renderTargetAndDepthStencil |= g_dirtyStates.pipelineState;
        break;
    }
    case D3DRS_CLIPPLANEENABLE:
    {
        // HACK: Only check for clip pane 0
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.clipPlaneEnabled, (value & 1) == 1);
    }
    }
}

static std::unique_ptr<RenderShader> g_copyShader;

static std::unique_ptr<RenderShader> g_copyColorShader;
static ankerl::unordered_dense::map<RenderFormat, std::unique_ptr<RenderPipeline>> g_copyColorPipelines;
static std::unique_ptr<RenderPipeline> g_copyDepthPipeline;

static std::unique_ptr<RenderShader> g_resolveMsaaColorShaders[3];
static ankerl::unordered_dense::map<RenderFormat, std::array<std::unique_ptr<RenderPipeline>, 3>> g_resolveMsaaColorPipelines;
static std::unique_ptr<RenderPipeline> g_resolveMsaaDepthPipelines[3];

#ifdef _WIN32
static bool DetectWine()
{
    HMODULE dllHandle = GetModuleHandle("ntdll.dll");
    return dllHandle != nullptr && GetProcAddress(dllHandle, "wine_get_version") != nullptr;
}
#endif

static constexpr size_t TEXTURE_DESCRIPTOR_SIZE = 32768;
static constexpr size_t SAMPLER_DESCRIPTOR_SIZE = 1024;

static std::unique_ptr<RenderPipelineLayout> g_imPipelineLayout;
static std::unique_ptr<RenderPipeline> g_imPipeline;
static std::unique_ptr<RenderPipeline> g_imAdditivePipeline;

void Video::ExecuteCopyCommandList(const std::function<void(RenderCommandList*)>& function)
{
    std::lock_guard lock(g_copyMutex);

    g_copyCommandList->begin();
    function(g_copyCommandList.get());
    g_copyCommandList->end();
    g_copyQueue->executeCommandLists(g_copyCommandList.get(), g_copyCommandFence.get());
    g_copyQueue->waitForCommandFence(g_copyCommandFence.get());
}

struct ImGuiPushConstants
{
    ImVec2 boundsMin{};
    ImVec2 boundsMax{};
    ImU32 gradientTopLeft{};
    ImU32 gradientTopRight{};
    ImU32 gradientBottomRight{};
    ImU32 gradientBottomLeft{};
    uint32_t shaderModifier{};
    uint32_t texture2DDescriptorIndex{};
    ImVec2 displaySize{};
    ImVec2 inverseDisplaySize{};
    ImVec2 origin{ 0.0f, 0.0f };
    ImVec2 scale{ 1.0f, 1.0f };
    ImVec2 proceduralOrigin{ 0.0f, 0.0f };
    float outline{};
};

static void CreateImGuiBackend()
{
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    // We scale and offset ImGui mouse events to adjust for viewports that differ from the window size.
    // With ImGui's default trickle behavior, we may scale the same event multiple times, so disable it.
    io.ConfigInputTrickleEventQueue = false;

    InitImGuiUtils();
    OptionsMenu::Init();
    InstallerWizard::Init();

    ImGui_ImplSDL3_InitForOther(GameWindow::s_pWindow);

    RenderPipelineLayoutBuilder pipelineLayoutBuilder;
    pipelineLayoutBuilder.begin(false, true);

    RenderDescriptorSetBuilder descriptorSetBuilder;
    descriptorSetBuilder.begin();
    descriptorSetBuilder.addTexture(0, TEXTURE_DESCRIPTOR_SIZE);
    descriptorSetBuilder.end(true, TEXTURE_DESCRIPTOR_SIZE);
    pipelineLayoutBuilder.addDescriptorSet(descriptorSetBuilder);

    descriptorSetBuilder.begin();
    descriptorSetBuilder.addSampler(0, SAMPLER_DESCRIPTOR_SIZE);
    descriptorSetBuilder.end(true, SAMPLER_DESCRIPTOR_SIZE);
    pipelineLayoutBuilder.addDescriptorSet(descriptorSetBuilder);

    pipelineLayoutBuilder.addPushConstant(0, 2, sizeof(ImGuiPushConstants), RenderShaderStageFlag::VERTEX | RenderShaderStageFlag::PIXEL);

    pipelineLayoutBuilder.end();
    g_imPipelineLayout = pipelineLayoutBuilder.create(g_device.get());

    auto vertexShader = CREATE_SHADER_STEREO(imgui_vs);
    auto pixelShader = CREATE_SHADER_STEREO(imgui_ps);

    RenderInputElement inputElements[3];
    inputElements[0] = RenderInputElement("POSITION", 0, 0, RenderFormat::R32G32_FLOAT, 0, offsetof(ImDrawVert, pos));
    inputElements[1] = RenderInputElement("TEXCOORD", 0, 1, RenderFormat::R32G32_FLOAT, 0, offsetof(ImDrawVert, uv));
    inputElements[2] = RenderInputElement("COLOR", 0, 2, RenderFormat::R8G8B8A8_UNORM, 0, offsetof(ImDrawVert, col));

    RenderInputSlot inputSlot(0, sizeof(ImDrawVert));

    RenderGraphicsPipelineDesc pipelineDesc;
    pipelineDesc.pipelineLayout = g_imPipelineLayout.get();
    pipelineDesc.vertexShader = vertexShader.get();
    pipelineDesc.pixelShader = pixelShader.get();
    pipelineDesc.renderTargetFormat[0] = BACKBUFFER_FORMAT;
    pipelineDesc.renderTargetBlend[0] = RenderBlendDesc::AlphaBlend();
    pipelineDesc.renderTargetCount = 1;
    pipelineDesc.inputElements = inputElements;
    pipelineDesc.inputElementsCount = std::size(inputElements);
    pipelineDesc.inputSlots = &inputSlot;
    pipelineDesc.inputSlotsCount = 1;
    g_imPipeline = CreateHostPipeline(pipelineDesc);

    pipelineDesc.renderTargetBlend[0].dstBlend = RenderBlend::ONE;
    g_imAdditivePipeline = CreateHostPipeline(pipelineDesc);

    // VR: into the HUD panel's texture, where alpha is coverage, additive
    // drawing leaves it as it is.
    pipelineDesc.renderTargetBlend[0].srcBlendAlpha = RenderBlend::ZERO;
    pipelineDesc.renderTargetBlend[0].dstBlendAlpha = RenderBlend::ONE;
    g_imHudAdditivePipeline = CreateHostPipeline(pipelineDesc);
}

static void CheckSwapChain()
{
    // In VR the headset paces the game; the window is only a mirror and must never block on vsync.
    g_swapChain->setVsyncEnabled(Config::VSync && !VR::IsActive());
    g_swapChainValid &= !g_swapChain->needsResize();

    if (!g_swapChainValid)
    {
        const auto previousWidth = g_swapChain->getWidth();
        const auto previousHeight = g_swapChain->getHeight();

        Video::WaitForGPU();
        g_backBuffer->framebuffers.clear();
        PurgeSurfaceVariantFramebuffers();
        g_swapChainValid = g_swapChain->resize();

        // In VR the game's resolution does not follow the window.
        Video::s_needsResize |= g_swapChainValid && !VR::IsActive() &&
            (g_swapChain->getWidth() != previousWidth || g_swapChain->getHeight() != previousHeight);

        while (g_renderSemaphores.size() < g_swapChain->getTextureCount())
            g_renderSemaphores.emplace_back(g_device->createCommandSemaphore());
    }

    if (g_swapChainValid)
    {
        g_swapChainAcquireProfiler.Begin();
        g_swapChainValid = g_swapChain->acquireTexture(g_acquireSemaphores[g_frame].get(), &g_backBufferIndex);
        g_swapChainAcquireProfiler.End();
    }

    if (Video::s_needsResize)
        Video::ComputeViewportDimensions();

    g_backBuffer->width = Video::s_viewportWidth;
    g_backBuffer->height = Video::s_viewportHeight;
}

// VR: the HUD panel's texture follows the back buffer's size. Only made in VR
// and for [VR] VRDebugReplay's desktop test.
static void UpdateVRHudSurface(uint32_t width, uint32_t height)
{
    if (!VR::IsActive() && !Config::VRDebugReplay)
        return;

    if (g_vrHudSurface != nullptr && g_vrHudSurface->width == width && g_vrHudSurface->height == height)
        return;

    if (g_vrHudSurface == nullptr)
    {
        g_vrHudSurface = std::make_unique<GuestSurface>();
        g_vrHudSurface->type = ResourceType::RenderTarget;
        g_vrHudSurface->format = BACKBUFFER_FORMAT;
        g_vrHudSurface->descriptorIndex = g_textureDescriptorAllocator.allocate();
        VRTagResource(g_vrHudSurface.get(), "vrhud");
    }
    else
    {
        Video::WaitForGPU(); // Only when the game's screen changes size.
    }

    g_vrHudSurface->framebuffers.clear();
    g_vrHudSurface->textureHolder = g_device->createTexture(RenderTextureDesc::Texture2D(width, height, 1, BACKBUFFER_FORMAT, RenderTextureFlag::RENDER_TARGET));
    g_vrHudSurface->texture = g_vrHudSurface->textureHolder.get();
    g_vrHudSurface->width = width;
    g_vrHudSurface->height = height;
    g_vrHudSurface->layout = RenderTextureLayout::UNKNOWN;
    SetHostTextureDescriptor(g_vrHudSurface->descriptorIndex, g_vrHudSurface->texture, BACKBUFFER_FORMAT, g_vrHudSurface->textureView);
}

static void BeginCommandList()
{
    g_renderTarget = g_backBuffer;
    g_depthStencil = nullptr;
    g_framebuffer = nullptr;

    g_pipelineState.renderTargetFormat = BACKBUFFER_FORMAT;
    g_pipelineState.depthStencilFormat = RenderFormat::UNKNOWN;

    // In VR the game renders into the intermediary texture, which is then copied
    // to the headset, also while the window is minimised.
    if (g_swapChainValid || VR::IsActive())
    {
        uint32_t width = Video::s_viewportWidth;
        uint32_t height = Video::s_viewportHeight;

        if (g_intermediaryBackBufferTextureWidth != width ||
            g_intermediaryBackBufferTextureHeight != height)
        {
            if (g_intermediaryBackBufferTextureDescriptorIndex == NULL)
                g_intermediaryBackBufferTextureDescriptorIndex = g_textureDescriptorAllocator.allocate();

            Video::WaitForGPU(); // Fine to wait for GPU, this'll only happen during resize.

            // Single-pass stereo: a layer per eye.
            RenderTextureDesc intermediaryDesc = RenderTextureDesc::Texture2D(width, height, 1, BACKBUFFER_FORMAT, RenderTextureFlag::RENDER_TARGET);
            intermediaryDesc.arraySize = g_vrSinglePass ? 2 : 1;
            g_intermediaryBackBufferTexture = g_device->createTexture(intermediaryDesc);
            SetHostTextureDescriptor(g_intermediaryBackBufferTextureDescriptorIndex, g_intermediaryBackBufferTexture.get(), BACKBUFFER_FORMAT, g_intermediaryBackBufferTextureView);

            g_intermediaryBackBufferTextureWidth = width;
            g_intermediaryBackBufferTextureHeight = height;

            g_backBuffer->framebuffers.clear();
            PurgeSurfaceVariantFramebuffers();

            g_backBuffer->texture = g_intermediaryBackBufferTexture.get();
            g_backBuffer->layout = RenderTextureLayout::UNKNOWN;
            DiscardTexture(g_backBuffer, RenderTextureLayout::COLOR_WRITE);
        }

        g_backBuffer->texture = g_intermediaryBackBufferTexture.get();

        UpdateVRHudSurface(width, height);

        // VR: the output texture has the headset images' size, the game's
        // picture being stretched into it.
        uint32_t outputWidth = VR::GetRenderWidth();
        uint32_t outputHeight = VR::GetRenderHeight();

        if (VR::IsActive() && (g_vrOutputTextureWidth != outputWidth || g_vrOutputTextureHeight != outputHeight))
        {
            if (g_vrOutputTextureDescriptorIndex == NULL)
                g_vrOutputTextureDescriptorIndex = g_textureDescriptorAllocator.allocate();

            Video::WaitForGPU(); // Only when the headset's resolution changes.

            g_vrOutputFramebuffer.reset();
            g_vrOutputTexture = g_device->createTexture(RenderTextureDesc::Texture2D(outputWidth, outputHeight, 1, VR::GetImageFormat(), RenderTextureFlag::RENDER_TARGET));
            SetHostTextureDescriptor(g_vrOutputTextureDescriptorIndex, g_vrOutputTexture.get(), VR::GetImageFormat(), g_vrOutputTextureView);

            RenderFramebufferDesc framebufferDesc;
            const RenderTexture* colorAttachment = g_vrOutputTexture.get();
            framebufferDesc.colorAttachments = &colorAttachment;
            framebufferDesc.colorAttachmentsCount = 1;
            g_vrOutputFramebuffer = g_device->createFramebuffer(framebufferDesc);

            g_vrOutputTextureWidth = outputWidth;
            g_vrOutputTextureHeight = outputHeight;
        }
    }
    else if (g_intermediaryBackBufferTexture != nullptr)
    {
        g_backBuffer->texture = g_intermediaryBackBufferTexture.get();
    }
    else
    {
        g_backBuffer->texture = g_backBuffer->textureHolder.get();
    }

    g_backBuffer->layerCount = g_backBuffer->texture != nullptr && g_backBuffer->texture == g_intermediaryBackBufferTexture.get() && g_vrSinglePass ? 2 : 1;
    g_backBuffer->layout = RenderTextureLayout::UNKNOWN;

    for (size_t i = 0; i < 16; i++)
    {
        g_sharedConstants.texture2DIndices[i] = TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D;
        g_sharedConstants.texture2DArrayIndices[i] = TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D_ARRAY;
        g_sharedConstants.textureCubeIndices[i] = TEXTURE_DESCRIPTOR_NULL_TEXTURE_CUBE;
    }

    memset(g_textures, 0, sizeof(g_textures));

    auto& commandList = g_commandLists[g_frame];

    commandList->begin();
    commandList->resetQueryPool(g_queryPools[g_frame].get(), 0, NUM_QUERIES);
    commandList->writeTimestamp(g_queryPools[g_frame].get(), 0);
    commandList->setGraphicsPipelineLayout(g_pipelineLayout.get());
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 0);
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 1);
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 2);
    commandList->setGraphicsDescriptorSet(g_samplerDescriptorSet.get(), 3);
    commandList->setGraphicsDescriptorSet(g_conditionalSurveyDescriptorSet.get(), 4);

    g_readyForCommands = true;
    g_readyForCommands.notify_one();
}

template<typename T>
static void ApplyLowEndDefault(ConfigDef<T> &configDef, T newDefault, bool &changed)
{
    if (configDef.IsDefaultValue() && !configDef.IsLoadedFromConfig)
    {
        configDef = newDefault;
        changed = true;
    }

    configDef.DefaultValue = newDefault;
}

static void ApplyLowEndDefaults()
{
    bool changed = false;

    ApplyLowEndDefault(Config::AntiAliasing, EAntiAliasing::MSAA2x, changed);
    ApplyLowEndDefault(Config::ShadowResolution, EShadowResolution::x1024, changed);
    ApplyLowEndDefault(Config::ReflectionResolution, EReflectionResolution::Quarter, changed);
    ApplyLowEndDefault(Config::TransparencyAntiAliasing, false, changed);

    if (changed)
    {
        Config::Save();
    }
}

using RenderInterfaceFunction = std::unique_ptr<RenderInterface>();

// vrVulkan: the graphics API of the VR session, if VR is initialised.
static bool TryCreateHostDevice(std::vector<RenderInterfaceFunction*>& interfaceFunctions, bool graphicsApiRetry, bool vrVulkan)
{
#ifdef MARATHON_RECOMP_D3D12
    // Never silently move a VR session to Vulkan.
    bool allowVulkanRedirection = !VR::IsInitialized();

    if (graphicsApiRetry)
    {
        // If we are attempting to create again after a reboot due to a crash, swap the order.
        g_backend = (g_backend == Backend::VULKAN) ? Backend::D3D12 : Backend::VULKAN;

        // Don't allow redirection to Vulkan if we are retrying after a crash,
        // so the user can at least boot the game with D3D12 if Vulkan fails to work.
        allowVulkanRedirection = false;
    }
#endif

    for (size_t i = 0; i < interfaceFunctions.size(); i++)
    {
        RenderInterfaceFunction* interfaceFunction = interfaceFunctions[i];

#ifdef MARATHON_RECOMP_D3D12
        // Wrap the device creation in __try/__except to survive from driver crashes.
        __try
#endif
        {
            g_interface = interfaceFunction();
            if (g_interface == nullptr)
            {
                continue;
            }

            // The VR session's graphics API on the GPU the runtime requires.
            std::string vrAdapterName;
            if (VR::IsInitialized() && (interfaceFunction == CreateVulkanInterface) == vrVulkan)
                vrAdapterName = VR::GetAdapterName(g_interface.get());

            g_device = g_interface->createDevice(!vrAdapterName.empty() ? vrAdapterName : Config::GraphicsDevice.Value);
            if (g_device != nullptr)
            {
                const RenderDeviceDescription &deviceDescription = g_device->getDescription();

#if defined(MARATHON_RECOMP_D3D12)
                if (interfaceFunction == CreateD3D12Interface)
                {
                    if (allowVulkanRedirection)
                    {
                        bool redirectToVulkan = false;

                        if (deviceDescription.vendor == RenderDeviceVendor::INTEL)
                        {
                            // Intel drivers on D3D12 may corrupt the radar map mask, redirect to Vulkan for now.
                            if (Config::GraphicsAPI == EGraphicsAPI::Auto)
                                redirectToVulkan = true;
                        }

                        if (redirectToVulkan)
                        {
                            g_device.reset();
                            g_interface.reset();

                            // In case Vulkan fails to initialize, we will try D3D12 again afterwards,
                            // just to get the game to boot. This only really happens in very old Intel GPU drivers.
                            if (g_backend != Backend::VULKAN)
                            {
                                interfaceFunctions.push_back(CreateD3D12Interface);
                                allowVulkanRedirection = false;
                            }

                            continue;
                        }
                    }
                }

                g_backend = (interfaceFunction == CreateVulkanInterface) ? Backend::VULKAN : Backend::D3D12;
#elif defined(MARATHON_RECOMP_METAL)
                g_backend = (interfaceFunction == CreateVulkanInterface) ? Backend::VULKAN : Backend::METAL;
#endif
                // Enable triangle strip workaround if we are on AMD, as there is a bug where
                // restart indices cause triangles to be culled incorrectly. Converting them to degenerate triangles fixes it.
                g_triangleStripWorkaround = (deviceDescription.vendor == RenderDeviceVendor::AMD);

                // AMD depth resolve is leaving the destination empty for some reason.
                // Intel behavior is not confirmed, but we redirect to Vulkan already for other reasons.
                g_hardwareDepthResolve = (deviceDescription.vendor != RenderDeviceVendor::AMD);

                break;
            }
        }
#ifdef MARATHON_RECOMP_D3D12
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            if (graphicsApiRetry)
            {
                // If we were retrying, and this also failed, then we'll show the user neither of the graphics APIs succeeded.
                return false;
            }
            else
            {
                // If this is the first crash we ran into, reboot and try the other graphics API.
                os::process::StartProcess(os::process::GetExecutablePath(), { "--graphics-api-retry" });
                std::_Exit(0);
            }
        }
#endif
    }

    return true;
}

RenderDevice* Video::GetRenderDevice()
{
    return g_device.get();
}

bool Video::CreateHostDevice(const char* sdlVideoDriver, bool graphicsApiRetry)
{
    for (uint32_t i = 0; i < 16; i++)
        g_inputSlots[i].index = i;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    GameWindow::Init(sdlVideoDriver);

    // OpenXR must find the headset before the device exists: the runtime decides
    // the GPU, and for Vulkan the extensions plume enables. The session uses the
    // graphics API the game would pick (Vulkan under Wine or when chosen, D3D12
    // otherwise); a retry after a crash stays flat.
    bool vrVulkan = false;
#ifdef MARATHON_RECOMP_D3D12
    vrVulkan = DetectWine() || Config::GraphicsAPI == EGraphicsAPI::Vulkan;
#endif
    if (VR::s_requested && !graphicsApiRetry)
        VR::Init(vrVulkan);

#if defined(MARATHON_RECOMP_D3D12)
    g_backend =(DetectWine() || Config::GraphicsAPI == EGraphicsAPI::Vulkan) ? Backend::VULKAN : Backend::D3D12;
#elif defined(MARATHON_RECOMP_METAL)
    g_backend = Config::GraphicsAPI == EGraphicsAPI::Vulkan ? Backend::VULKAN : Backend::METAL;
#endif

    // Attempt to create the possible backends using a vector of function pointers. Whichever succeeds first will be the chosen API.
    std::vector<RenderInterfaceFunction*> interfaceFunctions;

#ifdef MARATHON_RECOMP_D3D12
    interfaceFunctions.push_back((g_backend == Backend::VULKAN) ? CreateVulkanInterface : CreateD3D12Interface);
    interfaceFunctions.push_back((g_backend == Backend::VULKAN) ? CreateD3D12Interface : CreateVulkanInterface);
#elif defined(MARATHON_RECOMP_METAL)
    interfaceFunctions.push_back((g_backend == Backend::VULKAN) ? CreateVulkanInterface : CreateMetalInterface);
    interfaceFunctions.push_back((g_backend == Backend::VULKAN) ? CreateMetalInterface : CreateVulkanInterface);
#else
    interfaceFunctions.push_back(CreateVulkanInterface);
#endif

    if (!TryCreateHostDevice(interfaceFunctions, graphicsApiRetry, vrVulkan))
    {
        VR::Shutdown();
        return false;
    }

    if (g_device == nullptr)
    {
        VR::Shutdown();
        return false;
    }

    if (VR::IsInitialized() && (g_backend == Backend::VULKAN) != vrVulkan)
    {
        LOGFN_WARNING("[VR] {} could not be used for the VR session. The game will run without VR.", vrVulkan ? "Vulkan" : "D3D12");
        VR::Shutdown();
    }

#ifdef MARATHON_RECOMP_D3D12
    if (graphicsApiRetry)
    {
        // If we managed to create a device after retrying it in a reboot, remember the one we picked.
        Config::GraphicsAPI = g_backend == Backend::VULKAN ? EGraphicsAPI::Vulkan : EGraphicsAPI::D3D12;
    }
#endif

    g_capabilities = g_device->getCapabilities();

    constexpr uint64_t LowEndMemoryLimit = 2048ULL * 1024ULL * 1024ULL;
    RenderDeviceDescription deviceDescription = g_device->getDescription();
    bool lowEndType = deviceDescription.type != RenderDeviceType::UNKNOWN && deviceDescription.type != RenderDeviceType::DISCRETE;
    bool lowEndMemory = deviceDescription.dedicatedVideoMemory < LowEndMemoryLimit;
    bool lowEndUMA = deviceDescription.type == RenderDeviceType::UNKNOWN && g_capabilities.uma;
    if (lowEndType || lowEndMemory || lowEndUMA)
    {
        // Switch to low end defaults if a non-discrete GPU was detected or a low amount of VRAM was detected.
        // Checking for UMA on D3D12 seems to be a reliable way to detect integrated GPUs.
        ApplyLowEndDefaults();
    }

    const RenderSampleCounts colourSampleCount = g_device->getSampleCountsSupported(RenderFormat::R16G16B16A16_FLOAT);
    const RenderSampleCounts depthSampleCount  = g_device->getSampleCountsSupported(RenderFormat::D32_FLOAT);
    const RenderSampleCounts commonSampleCount = colourSampleCount & depthSampleCount;

    // Disable specific MSAA levels if they are not supported.
    if ((commonSampleCount & RenderSampleCount::COUNT_2) == 0)
        Config::AntiAliasing.InaccessibleValues.emplace(EAntiAliasing::MSAA2x);
    if ((commonSampleCount & RenderSampleCount::COUNT_4) == 0)
        Config::AntiAliasing.InaccessibleValues.emplace(EAntiAliasing::MSAA4x);
    if ((commonSampleCount & RenderSampleCount::COUNT_8) == 0)
        Config::AntiAliasing.InaccessibleValues.emplace(EAntiAliasing::MSAA8x);

    // Set Anti-Aliasing to nearest supported level.
    Config::AntiAliasing.SnapToNearestAccessibleValue(false);

    g_queue = g_device->createCommandQueue(RenderCommandListType::DIRECT);

    for (auto& commandList : g_commandLists)
        commandList = g_queue->createCommandList();

    for (auto& commandFence : g_commandFences)
        commandFence = g_device->createCommandFence();

    for (auto& queryPool : g_queryPools)
        queryPool = g_device->createQueryPool(NUM_QUERIES);

    g_waitCommandList = g_queue->createCommandList();
    g_waitCommandFence = g_device->createCommandFence();

    g_copyQueue = g_device->createCommandQueue(RenderCommandListType::COPY);
    g_copyCommandList = g_copyQueue->createCommandList();
    g_copyCommandFence = g_device->createCommandFence();

    // The session uses the direct queue, so the runtime orders its reads of the
    // headset images after the render thread's copies into them.
    if (VR::IsInitialized() && !VR::CreateSession(g_device.get(), g_queue.get()))
    {
        LOGN_WARNING("[VR] The OpenXR session could not be created. The game will run without VR.");
        VR::Shutdown();
    }

    // The motion controllers join the first player's pads.
    if (VR::IsActive())
        HID::AttachVRGamepad();

    // Single-pass stereo needs vertex shaders that pick the layer and the
    // viewport they draw into.
    if (VR::IsActive() || Config::VRDiagnostics)
    {
        LOGFN("[VR] Vertex shaders {} choose the render target layer and viewport (for single-pass stereo).",
            g_capabilities.vertexShaderLayerAndViewport ? "can" : "cannot");
    }

#ifdef MARATHON_RECOMP_OPENXR
    // Single-pass stereo: every shader from its stereo variant, every 2D view
    // an array view, and a layer per eye in the targets the game draws its
    // view into, decided before any of them exists. In the headset with
    // [VR] VRSinglePass; flat with [VR] VRDebugSinglePass's desktop test.
    if (VR::IsActive() ? Config::VRSinglePass : Config::VRDebugSinglePass)
    {
        const size_t stereoCacheSize = (g_backend == Backend::VULKAN) ?
            g_stereoSpirvCacheDecompressedSize : g_stereoDxilCacheDecompressedSize;

        if (!g_capabilities.vertexShaderLayerAndViewport)
            LOGN_WARNING("[VR] Single-pass stereo off: vertex shaders cannot choose the render target layer. Each frame is drawn twice instead.");
        else if (stereoCacheSize == 0)
            LOGN_WARNING("[VR] Single-pass stereo off: the build has no stereo shaders. Each frame is drawn twice instead.");
        else
            g_vrSinglePass = true;

        if (g_vrSinglePass && VR::IsActive())
            LOGN("[VR] Single-pass stereo on: both eyes are drawn at once.");
        else if (g_vrSinglePass)
            LOGN("[VR] Single-pass stereo on, for [VR] VRDebugSinglePass: the window shows the right eye's layer.");
    }
#endif

    g_vrPartialConstantUploads = Config::VRPartialConstantUploads && (VR::IsActive() || g_vrSinglePass || Config::VRDebugReplay);

    if (g_vrPartialConstantUploads && (VR::IsActive() || Config::VRDiagnostics))
        LOGN("[VR] The draws upload only the constant registers their shaders declare.");

    LoadEmbeddedResources();

    if (g_backend == Backend::D3D12)
    {
        g_discardCommandList = g_queue->createCommandList();
        g_discardCommandFence = g_device->createCommandFence();
    }

    uint32_t bufferCount = 2;

    switch (Config::TripleBuffering)
    {
    case ETripleBuffering::Auto:
        switch (g_backend) {
        case Backend::VULKAN:
            // Defaulting to 3 is fine if presentWait as supported, as the maximum frame latency allowed is only 1.
            bufferCount = g_device->getCapabilities().presentWait ? 3 : 2;
            break;
        case Backend::D3D12:
            // Defaulting to 3 is fine on D3D12 thanks to flip discard model.
            bufferCount = 3;
            break;
        case Backend::METAL:
            bufferCount = 2;
            break;
        }

        break;
    case ETripleBuffering::On:
        bufferCount = 3;
        break;
    case ETripleBuffering::Off:
        bufferCount = 2;
        break;
    }

    RenderSwapChainDesc swapChainDesc;
    swapChainDesc.renderWindow = GameWindow::s_renderWindow;
    swapChainDesc.textureCount = bufferCount;
    swapChainDesc.format = BACKBUFFER_FORMAT;
    swapChainDesc.maxFrameLatency = Config::MaxFrameLatency;
    swapChainDesc.enablePresentWait = g_capabilities.presentWait;

    g_swapChain = g_queue->createSwapChain(swapChainDesc);
    g_swapChain->setVsyncEnabled(Config::VSync);
    g_swapChainValid = !g_swapChain->needsResize();

    for (auto& acquireSemaphore : g_acquireSemaphores)
        acquireSemaphore = g_device->createCommandSemaphore();

    g_renderSemaphores.resize(g_swapChain->getTextureCount());

    for (auto& renderSemaphore : g_renderSemaphores)
        renderSemaphore = g_device->createCommandSemaphore();

    RenderPipelineLayoutBuilder pipelineLayoutBuilder;
    pipelineLayoutBuilder.begin(false, true);

    RenderDescriptorSetBuilder descriptorSetBuilder;
    descriptorSetBuilder.begin();
    descriptorSetBuilder.addTexture(0, TEXTURE_DESCRIPTOR_SIZE);
    descriptorSetBuilder.end(true, TEXTURE_DESCRIPTOR_SIZE);

    g_textureDescriptorSet = descriptorSetBuilder.create(g_device.get());

    for (size_t i = 0; i < TEXTURE_DESCRIPTOR_NULL_COUNT; i++)
    {
        auto& texture = g_blankTextures[i];
        auto& textureView = g_blankTextureViews[i];

        RenderTextureDesc desc;
        desc.width = 1;
        desc.height = 1;
        desc.depth = 1;
        desc.mipLevels = 1;
        desc.format = RenderFormat::R8_UNORM;

        RenderTextureViewDesc viewDesc;
        viewDesc.format = desc.format;
        viewDesc.componentMapping = RenderComponentMapping(RenderSwizzle::ZERO, RenderSwizzle::ZERO, RenderSwizzle::ZERO, RenderSwizzle::ZERO);
        viewDesc.mipLevels = 1;

        switch (i)
        {
        case TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D:
        case TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D_ARRAY:
            desc.dimension = RenderTextureDimension::TEXTURE_2D;
            desc.arraySize = 1;
            viewDesc.dimension = GetShaderViewDimension(RenderTextureViewDimension::TEXTURE_2D);
            break;

        case TEXTURE_DESCRIPTOR_NULL_TEXTURE_CUBE:
            desc.dimension = RenderTextureDimension::TEXTURE_2D;
            desc.arraySize = 6;
            desc.flags = RenderTextureFlag::CUBE;
            viewDesc.dimension = RenderTextureViewDimension::TEXTURE_CUBE;
            break;

        default:
            assert(false && "Unknown null descriptor dimension");
            break;
        }

        texture = g_device->createTexture(desc);
        textureView = texture->createTextureView(viewDesc);

        g_textureDescriptorSet->setTexture(i, texture.get(), RenderTextureLayout::SHADER_READ, textureView.get());
    }

    pipelineLayoutBuilder.addDescriptorSet(descriptorSetBuilder);
    pipelineLayoutBuilder.addDescriptorSet(descriptorSetBuilder);
    pipelineLayoutBuilder.addDescriptorSet(descriptorSetBuilder);

    descriptorSetBuilder.begin();
    descriptorSetBuilder.addSampler(0, SAMPLER_DESCRIPTOR_SIZE);
    descriptorSetBuilder.end(true, SAMPLER_DESCRIPTOR_SIZE);

    g_samplerDescriptorSet = descriptorSetBuilder.create(g_device.get());
    auto& [descriptorIndex, sampler] = g_samplerStates[XXH3_64bits(&g_samplerDescs[0], sizeof(RenderSamplerDesc))];
    descriptorIndex = 1;
    sampler = g_device->createSampler(g_samplerDescs[0]);
    g_samplerDescriptorSet->setSampler(0, sampler.get());

    pipelineLayoutBuilder.addDescriptorSet(descriptorSetBuilder);

    RenderBufferDesc conditionalSurveyBufferDesc;
    conditionalSurveyBufferDesc.size = CONDITIONAL_SURVEY_MAX * sizeof(uint32_t) * (g_vrSinglePass ? 2 : 1); // Single-pass stereo: a slot per eye.
    conditionalSurveyBufferDesc.heapType = RenderHeapType::DEFAULT;
    conditionalSurveyBufferDesc.flags = RenderBufferFlag::STORAGE | RenderBufferFlag::UNORDERED_ACCESS;
    g_conditionalSurveyBuffer = g_device->createBuffer(conditionalSurveyBufferDesc);

    RenderDescriptorSetBuilder conditionalSurveyDescriptorSetBuilder;
    conditionalSurveyDescriptorSetBuilder.begin();
    conditionalSurveyDescriptorSetBuilder.addReadWriteStructuredBuffer(0);
    conditionalSurveyDescriptorSetBuilder.end();
    g_conditionalSurveyDescriptorSet = conditionalSurveyDescriptorSetBuilder.create(g_device.get());

    RenderBufferStructuredView conditionalSurveyStructuredView(sizeof(uint32_t));
    g_conditionalSurveyDescriptorSet->setBuffer(0, g_conditionalSurveyBuffer.get(), 0, &conditionalSurveyStructuredView);

    pipelineLayoutBuilder.addDescriptorSet(conditionalSurveyDescriptorSetBuilder);

    if (g_backend != Backend::D3D12)
    {
        pipelineLayoutBuilder.addPushConstant(0, 4, 24, RenderShaderStageFlag::VERTEX | RenderShaderStageFlag::PIXEL);
    }
    else
    {
        pipelineLayoutBuilder.addRootDescriptor(0, 4, RenderRootDescriptorType::CONSTANT_BUFFER);
        pipelineLayoutBuilder.addRootDescriptor(1, 4, RenderRootDescriptorType::CONSTANT_BUFFER);
        pipelineLayoutBuilder.addRootDescriptor(2, 4, RenderRootDescriptorType::CONSTANT_BUFFER);
        pipelineLayoutBuilder.addPushConstant(3, 4, 4, RenderShaderStageFlag::PIXEL); // For copy/resolve shaders.
    }
    pipelineLayoutBuilder.end();

    g_pipelineLayout = pipelineLayoutBuilder.create(g_device.get());

    g_copyShader = CREATE_SHADER_STEREO(copy_vs);
    g_copyColorShader = CREATE_SHADER_STEREO(copy_color_ps);
    auto copyDepthShader = CREATE_SHADER_STEREO(copy_depth_ps);

    RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = g_pipelineLayout.get();
    desc.vertexShader = g_copyShader.get();
    desc.pixelShader = copyDepthShader.get();
    desc.depthFunction = RenderComparisonFunction::ALWAYS;
    desc.depthEnabled = true;
    desc.depthWriteEnabled = true;
    desc.depthTargetFormat = RenderFormat::D32_FLOAT_S8_UINT;
    g_copyDepthPipeline = CreateHostPipeline(desc);

    g_resolveMsaaColorShaders[0] = CREATE_SHADER_STEREO(resolve_msaa_color_2x);
    g_resolveMsaaColorShaders[1] = CREATE_SHADER_STEREO(resolve_msaa_color_4x);
    g_resolveMsaaColorShaders[2] = CREATE_SHADER_STEREO(resolve_msaa_color_8x);

    for (size_t i = 0; i < std::size(g_resolveMsaaDepthPipelines); i++)
    {
        std::unique_ptr<RenderShader> pixelShader;
        switch (i)
        {
        case 0:
            pixelShader = CREATE_SHADER_STEREO(resolve_msaa_depth_2x);
            break;
        case 1:
            pixelShader = CREATE_SHADER_STEREO(resolve_msaa_depth_4x);
            break;
        case 2:
            pixelShader = CREATE_SHADER_STEREO(resolve_msaa_depth_8x);
            break;
        }

        desc = {};
        desc.pipelineLayout = g_pipelineLayout.get();
        desc.vertexShader = g_copyShader.get();
        desc.pixelShader = pixelShader.get();
        desc.depthFunction = RenderComparisonFunction::ALWAYS;
        desc.depthEnabled = true;
        desc.depthWriteEnabled = true;
        desc.depthTargetFormat = RenderFormat::D32_FLOAT_S8_UINT;
        g_resolveMsaaDepthPipelines[i] = CreateHostPipeline(desc);
    }

    CreateReplacementShaders();
    CreateImGuiBackend();

    auto gammaCorrectionShader = CREATE_SHADER_STEREO(gamma_correction_ps);

    desc = {};
    desc.pipelineLayout = g_pipelineLayout.get();
    desc.vertexShader = g_copyShader.get();
    desc.pixelShader = gammaCorrectionShader.get();
    desc.renderTargetFormat[0] = BACKBUFFER_FORMAT;
    desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
    desc.renderTargetCount = 1;
    g_gammaCorrectionPipeline = CreateHostPipeline(desc);

    // VR: lays the HUD panel's texture (premultiplied) back over the back buffer.
    desc = {};
    desc.pipelineLayout = g_pipelineLayout.get();
    desc.vertexShader = g_copyShader.get();
    desc.pixelShader = g_copyColorShader.get();
    desc.renderTargetFormat[0] = BACKBUFFER_FORMAT;
    desc.renderTargetBlend[0].blendEnabled = true;
    desc.renderTargetBlend[0].srcBlend = RenderBlend::ONE;
    desc.renderTargetBlend[0].dstBlend = RenderBlend::INV_SRC_ALPHA;
    desc.renderTargetBlend[0].blendOp = RenderBlendOperation::ADD;
    desc.renderTargetBlend[0].srcBlendAlpha = RenderBlend::ZERO;
    desc.renderTargetBlend[0].dstBlendAlpha = RenderBlend::ONE;
    desc.renderTargetBlend[0].blendOpAlpha = RenderBlendOperation::ADD;
    desc.renderTargetCount = 1;
    g_vrHudCompositePipeline = CreateHostPipeline(desc);

#ifdef MARATHON_RECOMP_OPENXR
    if (VR::IsActive())
    {
        auto hudShader = CREATE_SHADER_STEREO(xr_hud_ps);

        desc = {};
        desc.pipelineLayout = g_pipelineLayout.get();
        desc.vertexShader = g_copyShader.get();
        desc.pixelShader = hudShader.get();
        desc.renderTargetFormat[0] = VR::GetImageFormat();
        desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
        desc.renderTargetCount = 1;
        g_vrHudOutputPipeline = CreateHostPipeline(desc);

        auto outputShader = CREATE_SHADER_STEREO(xr_output_ps);

        desc = {};
        desc.pipelineLayout = g_pipelineLayout.get();
        desc.vertexShader = g_copyShader.get();
        desc.pixelShader = outputShader.get();
        desc.renderTargetFormat[0] = VR::GetImageFormat();
        desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
        desc.renderTargetCount = 1;
        g_vrOutputPipeline = CreateHostPipeline(desc);

        auto mirrorShader = CREATE_SHADER_STEREO(xr_blit_ps);

        desc = {};
        desc.pipelineLayout = g_pipelineLayout.get();
        desc.vertexShader = g_copyShader.get();
        desc.pixelShader = mirrorShader.get();
        desc.renderTargetFormat[0] = BACKBUFFER_FORMAT;
        desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
        desc.renderTargetCount = 1;
        g_vrMirrorPipeline = CreateHostPipeline(desc);
    }
#endif

    // NOTE: We initially allocate this on host memory to make the installer work, even if the 4 GB memory allocation fails.
    g_backBufferHolder = std::make_unique<GuestSurface>();
    g_backBufferHolder->type = ResourceType::RenderTarget;

    g_backBuffer = g_backBufferHolder.get();
    g_backBuffer->width = 1280;
    g_backBuffer->height = 720;
    g_backBuffer->format = BACKBUFFER_FORMAT;
    g_backBuffer->textureHolder = g_device->createTexture(RenderTextureDesc::Texture2D(1, 1, 1, BACKBUFFER_FORMAT, RenderTextureFlag::RENDER_TARGET));

    ComputeViewportDimensions();
    CheckSwapChain();

    s_needsResize = false;

    BeginCommandList();

    RenderTextureBarrier blankTextureBarriers[TEXTURE_DESCRIPTOR_NULL_COUNT];
    for (size_t i = 0; i < TEXTURE_DESCRIPTOR_NULL_COUNT; i++)
        blankTextureBarriers[i] = RenderTextureBarrier(g_blankTextures[i].get(), RenderTextureLayout::SHADER_READ);

    g_commandLists[g_frame]->barriers(RenderBarrierStage::NONE, blankTextureBarriers, std::size(blankTextureBarriers));

    return true;
}

static uint32_t g_waitForGPUCount = 0;

void Video::WaitForGPU()
{
    g_waitForGPUCount++;

    // Wait for all queued frames to finish.
    for (size_t i = 0; i < NUM_FRAMES; i++)
    {
        if (g_commandListStates[i])
        {
            g_queue->waitForCommandFence(g_commandFences[i].get());
            g_commandListStates[i] = false;
        }
    }

    // Execute an empty command list and wait for it to end to guarantee that any remaining presentation has finished.
    g_waitCommandList->begin();
    g_waitCommandList->end();
    g_queue->executeCommandLists(g_waitCommandList.get(), g_waitCommandFence.get());
    g_queue->waitForCommandFence(g_waitCommandFence.get());
}

// VR: lets go of the headset before the game restarts, so that the new game
// finds it free. The session ends once the GPU is done with its images. The
// restart comes from the options menu's fader, while ImGui is drawn: the frame
// has not acquired the headset's images yet.
void Video::ShutdownVR()
{
    if (!VR::IsInitialized())
        return;

    WaitForGPU();
    VR::Shutdown();

    LOGN("[VR] The headset is released for the restart.");
}

static constexpr GuestRenderState g_implementedRenderStates[] =
{
    D3DRS_ZENABLE,
    D3DRS_ZWRITEENABLE,
    D3DRS_ALPHATESTENABLE,
    D3DRS_SRCBLEND,
    D3DRS_DESTBLEND,
    D3DRS_CULLMODE,
    D3DRS_ZFUNC,
    D3DRS_ALPHAREF,
    D3DRS_ALPHABLENDENABLE,
    D3DRS_BLENDOP,
    D3DRS_SCISSORTESTENABLE,
    D3DRS_SLOPESCALEDEPTHBIAS,
    D3DRS_DEPTHBIAS,
    D3DRS_SRCBLENDALPHA,
    D3DRS_DESTBLENDALPHA,
    D3DRS_BLENDOPALPHA,
    D3DRS_COLORWRITEENABLE,
    D3DRS_STENCILENABLE,
    D3DRS_TWOSIDEDSTENCILMODE,
    D3DRS_STENCILFAIL,
    D3DRS_STENCILZFAIL,
    D3DRS_STENCILPASS,
    D3DRS_STENCILFUNC,
    D3DRS_STENCILREF,
    D3DRS_STENCILMASK,
    D3DRS_STENCILWRITEMASK,
    D3DRS_CCW_STENCILFAIL,
    D3DRS_CCW_STENCILZFAIL,
    D3DRS_CCW_STENCILPASS,
    D3DRS_CCW_STENCILFUNC,
    D3DRS_CLIPPLANEENABLE
};

static uint32_t getSetAddress(uint32_t base, int index) {
    uint32_t entryOffset = index * 0xC;
    uint32_t entryAddress = base + entryOffset;
    uint32_t setAddress = entryAddress + sizeof(uint32_t);
    return setAddress;
}

static uint32_t CreateDevice(uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, be<uint32_t>* a6)
{
    g_xdbfTextureCache = std::unordered_map<uint16_t, GuestTexture*>();

    for (auto &achievement : g_xdbfWrapper.GetAchievements(XDBF_LANGUAGE_ENGLISH))
    {
        if (!achievement.pImageBuffer || !achievement.ImageBufferSize)
            continue;

        g_xdbfTextureCache[achievement.ID] =
            LoadTexture((uint8_t *)achievement.pImageBuffer, achievement.ImageBufferSize).release();
    }

    // Move backbuffer to guest memory.
    assert(!g_memory.IsInMemoryRange(g_backBuffer) && g_backBufferHolder != nullptr);
    g_backBuffer = g_userHeap.AllocPhysical<GuestSurface>(std::move(*g_backBufferHolder));
    VRTagResource(g_backBuffer, "backbuffer");

    // Check for stale reference. BeginCommandList() gets called before CreateDevice() which is where the assignment happens.
    if (g_renderTarget == g_backBufferHolder.get()) g_renderTarget = g_backBuffer;
    if (g_depthStencil == g_backBufferHolder.get()) g_depthStencil = g_backBuffer;

    // Free the host backbuffer.
    g_backBufferHolder = nullptr;

    auto device = g_userHeap.AllocPhysical<GuestDevice>();
    memset(device, 0, sizeof(*device));

    // Append render state functions to the end of guest function table.
    uint32_t functionOffsetUnimplemented = PPC_CODE_BASE + PPC_CODE_SIZE;
    g_memory.InsertFunction(functionOffsetUnimplemented, HostToGuestFunction<SetRenderStateUnimplemented>);

    uint32_t functionOffset = 0x82B79868;
    for (size_t i = 0; i < std::size(device->setRenderStateFunctions); i++) {
        device->setRenderStateFunctions[i] = functionOffsetUnimplemented;
    }

    // Point implemented states at the game's own setters, which are hooked by address.
    for (auto state : g_implementedRenderStates)
    {
        auto funcOffset = getSetAddress(functionOffset, state / 4);
        uint32_t addr = __builtin_bswap32(*static_cast<uint32_t *>(g_memory.Translate(funcOffset)));
        device->setRenderStateFunctions[state / 4] = addr;
    }

    for (size_t i = 0; i < std::size(device->setSamplerStateFunctions); i++)
        device->setSamplerStateFunctions[i] = *static_cast<uint32_t*>(g_memory.Translate(0x82B79CFC + i * 0xC));

    device->viewport.width = 1280.0f;
    device->viewport.height = 720.0f;
    device->viewport.maxZ = 1.0f;

    *a6 = g_memory.MapVirtual(device);

    return 0;
}

static void ProcRenderCommand(const RenderCommands::DestructResource& args)
{
    VRForgetResource(args.resource);
    g_tempResources[g_renderFrame].push_back(args.resource);
}

static void ProcRenderCommand(const RenderCommands::UnlockTextureRect& args)
{
    AddBarrier(args.texture, RenderTextureLayout::COPY_DEST);
    FlushBarriers();

    uint32_t pitch = ComputeTexturePitch(args.texture);
    uint32_t slicePitch = pitch * args.texture->height;

    auto allocation = g_uploadAllocators[g_frame].allocate(slicePitch, PLACEMENT_ALIGNMENT);
    memcpy(allocation.memory, args.texture->mappedMemory, slicePitch);

    // Single-pass stereo: into every layer, the same for each eye.
    for (uint32_t layer = 0; layer < args.texture->layerCount; layer++)
    {
        g_commandLists[g_frame]->copyTextureRegion(
            RenderTextureCopyLocation::Subresource(args.texture->texture, 0, layer),
            RenderTextureCopyLocation::PlacedFootprint(allocation.buffer, args.texture->format, args.texture->width, args.texture->height, 1, pitch / RenderFormatSize(args.texture->format), allocation.offset));
    }

    // VR: the right eye's replay uploads the same bytes again, from the upload
    // memory (kept until the frame's command list has run).
    if (g_vrRecording)
        g_vrRecordedCommands.emplace_back(RenderCommands::VRReplayUpload{ args.texture, allocation.buffer, allocation.offset, pitch });
}

static void ProcRenderCommand(const RenderCommands::VRReplayUpload& args)
{
    AddBarrier(args.texture, RenderTextureLayout::COPY_DEST);
    FlushBarriers();

    g_commandLists[g_frame]->copyTextureRegion(
        RenderTextureCopyLocation::Subresource(args.texture->texture, 0),
        RenderTextureCopyLocation::PlacedFootprint(args.buffer, args.texture->format, args.texture->width, args.texture->height, 1, args.pitch / RenderFormatSize(args.texture->format), args.offset));
}

static const char *DeviceTypeName(RenderDeviceType type)
{
    switch (type)
    {
    case RenderDeviceType::INTEGRATED:
        return "Integrated";
    case RenderDeviceType::DISCRETE:
        return "Discrete";
    case RenderDeviceType::VIRTUAL:
        return "Virtual";
    case RenderDeviceType::CPU:
        return "CPU";
    default:
        return "Unknown";
    }
}

static void DrawProfiler()
{
    const auto toggleProfiler = SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F1] != 0;

    if (!g_profilerWasToggled && toggleProfiler)
        g_profilerVisible = !g_profilerVisible;

    g_profilerWasToggled = toggleProfiler;

    if (!g_profilerVisible)
        return;

    const auto pFont = g_pFntRodin;
    const auto defaultFontScale = pFont->Scale;
    pFont->Scale = ImGui::GetDefaultFont()->FontSize / pFont->FontSize;
    ImGui::PushFont(pFont);

    if (ImGui::Begin("Profiler", &g_profilerVisible))
    {
        g_applicationValues[g_profilerValueIndex] = App::s_deltaTime * 1000.0;

        const auto applicationAvg = std::accumulate(g_applicationValues, g_applicationValues + PROFILER_VALUE_COUNT, 0.0) / PROFILER_VALUE_COUNT;
        const auto cpuFrameAvg = g_cpuFrameProfiler.UpdateAndReturnAverage();
        const auto gpuFrameAvg = g_gpuFrameProfiler.UpdateAndReturnAverage();
        const auto presentAvg = g_presentProfiler.UpdateAndReturnAverage();
        const auto frameFenceAvg = g_frameFenceProfiler.UpdateAndReturnAverage();
        const auto presentWaitAvg = g_presentWaitProfiler.UpdateAndReturnAverage();
        const auto swapChainAcquireAvg = g_swapChainAcquireProfiler.UpdateAndReturnAverage();

        if (ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (ImPlot::BeginPlot("Frame Time"))
            {
                ImPlot::SetupAxisLimits(ImAxis_Y1, 0.0, 20.0);
                ImPlot::SetupAxis(ImAxis_Y1, "ms", ImPlotAxisFlags_None);
                ImPlot::PlotLine<double>("Application", g_applicationValues, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::PlotLine<double>("CPU Frame", g_cpuFrameProfiler.values, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::PlotLine<double>("GPU Frame", g_gpuFrameProfiler.values, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::PlotLine<double>("Present", g_presentProfiler.values, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::PlotLine<double>("Present Wait", g_presentWaitProfiler.values, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::PlotLine<double>("Frame Fence", g_frameFenceProfiler.values, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::PlotLine<double>("Swap Chain Acquire", g_swapChainAcquireProfiler.values, PROFILER_VALUE_COUNT, 1.0, 0.0, ImPlotLineFlags_None, g_profilerValueIndex);
                ImPlot::EndPlot();
            }

            g_profilerValueIndex = (g_profilerValueIndex + 1) % PROFILER_VALUE_COUNT;

            if (ImGui::BeginTable("Performance", 5))
            {
                ImGui::TableSetupColumn("Name");
                ImGui::TableSetupColumn("Current Time");
                ImGui::TableSetupColumn("Average Time");
                ImGui::TableSetupColumn("Current FPS");
                ImGui::TableSetupColumn("Average FPS");
                ImGui::TableHeadersRow();

                auto drawPerfRow = [](const char* name, double ms, double msAvg, bool showFPS = false, double fps = 0, double fpsAvg = 0)
                {
                    ImGui::TableNextColumn();
                    ImGui::Text("%s", name);
                    ImGui::TableNextColumn();
                    ImGui::Text("%g ms", ms);
                    ImGui::TableNextColumn();
                    ImGui::Text("%g ms", msAvg);
                    ImGui::TableNextColumn();

                    if (showFPS)
                        ImGui::Text("%g FPS", fps);

                    ImGui::TableNextColumn();

                    if (showFPS)
                        ImGui::Text("%g FPS", fpsAvg);
                };

                // -------- Name ---------------- Current Time --------------------------- Average Time -------- Current FPS ----------------------------- Average FPS ---------- //
                drawPerfRow("Application",        App::s_deltaTime * 1000.0,               applicationAvg, true, 1.0 / App::s_deltaTime,                   1000.0 / applicationAvg);
                drawPerfRow("CPU Frame",          g_cpuFrameProfiler.value.load(),         cpuFrameAvg,    true, 1000.0 / g_cpuFrameProfiler.value.load(), 1000.0 / cpuFrameAvg   );
                drawPerfRow("GPU Frame",          g_gpuFrameProfiler.value.load(),         gpuFrameAvg,    true, 1000.0 / g_gpuFrameProfiler.value.load(), 1000.0 / gpuFrameAvg   );
                drawPerfRow("Present",            g_presentProfiler.value.load(),          presentAvg,     true, 1000.0 / g_presentProfiler.value.load(),  1000.0 / presentAvg    );
                drawPerfRow("Present Wait",       g_presentWaitProfiler.value.load(),      presentWaitAvg                                                                         );
                drawPerfRow("Frame Fence",        g_frameFenceProfiler.value.load(),       frameFenceAvg                                                                          );
                drawPerfRow("Swap Chain Acquire", g_swapChainAcquireProfiler.value.load(), swapChainAcquireAvg                                                                    );

                ImGui::EndTable();
            }

            ImGui::Separator();

            ImGui::Checkbox("Show FPS", &Config::ShowFPS.Value);
        }

        if (g_userHeap.heap && g_userHeap.physicalHeap)
        {
            if (ImGui::CollapsingHeader("Memory", ImGuiTreeNodeFlags_DefaultOpen))
            {
                std::lock_guard heapLock(g_userHeap.mutex);
                O1HeapDiagnostics heapDiagnostics = o1heapGetDiagnostics(g_userHeap.heap);

                std::lock_guard physicalHeapLock(g_userHeap.physicalMutex);
                O1HeapDiagnostics physicalHeapDiagnostics = o1heapGetDiagnostics(g_userHeap.physicalHeap);

                if (ImGui::BeginTable("Memory", 2))
                {
                    IMGUI_GENERIC_ROW("Heap Allocated", "%.2f MiB", static_cast<double>(heapDiagnostics.allocated / (1024.0 * 1024.0)));
                    IMGUI_GENERIC_ROW("Physical Heap Allocated", "%.2f MiB", static_cast<double>(physicalHeapDiagnostics.allocated / (1024.0 * 1024.0)));

                    ImGui::EndTable();
                }
            }
        }

        if (ImGui::CollapsingHeader("GPU", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const char* backend{};

            switch (g_backend)
            {
                case Backend::VULKAN:
                    backend = "Vulkan";
                    break;

                case Backend::D3D12:
                    backend = "D3D12";
                    break;

                case Backend::METAL:
                    backend = "Metal";
                    break;

                default:
                    backend = "Unknown";
                    break;
            }

            if (ImGui::BeginTable("GPU", 2))
            {
                IMGUI_GENERIC_ROW("API", "%s", backend);

                if (const auto pSDLVideoDriver = SDL_GetCurrentVideoDriver())
                    IMGUI_GENERIC_ROW("SDL Video Driver", "%s", pSDLVideoDriver);

                IMGUI_GENERIC_ROW("Device", "%s", g_device->getDescription().name.c_str());
                IMGUI_GENERIC_ROW("Device Type", "%s", DeviceTypeName(g_device->getDescription().type));
                IMGUI_GENERIC_ROW("VRAM", "%.2f MiB", static_cast<double>(g_device->getDescription().dedicatedVideoMemory) / (1024.0 * 1024.0));
                IMGUI_GENERIC_ROW("GPU Waits", "%u", g_waitForGPUCount);
                IMGUI_GENERIC_ROW("Buffer Uploads", "%u", g_bufferUploadCount.load());

                IMGUI_GENERIC_ROW("Resolution", "%ux%u (%ux%u) (%ux)",
                    Video::s_viewportWidth, Video::s_viewportHeight,
                    static_cast<uint32_t>(round(Video::s_viewportWidth * Config::ResolutionScale)),
                    static_cast<uint32_t>(round(Video::s_viewportHeight * Config::ResolutionScale)),
                    GetRenderSampleCount());

                ImGui::EndTable();
            }

            ImGui::Separator();

#ifdef ASYNC_PSO_DEBUG
            if (ImGui::TreeNode("Async PSO"))
            {
                if (ImGui::BeginTable("Async PSO", 2))
                {
                    IMGUI_GENERIC_ROW("Pipelines created in render thread", "%u", g_pipelinesCreatedInRenderThread.load());
                    IMGUI_GENERIC_ROW("Pipelines created asynchronously", "%u", g_pipelinesCreatedAsynchronously.load());
                    IMGUI_GENERIC_ROW("Pipelines dropped", "%u", g_pipelinesDropped.load());
                    IMGUI_GENERIC_ROW("Pipelines currently compiling", "%u", g_pipelinesCurrentlyCompiling.load());
                    IMGUI_GENERIC_ROW("Compiling pipeline tasks", "%u", g_compilingPipelineTaskCount.load());
                    IMGUI_GENERIC_ROW("Pending pipeline tasks", "%u", g_pendingPipelineTaskCount.load());

                    ImGui::EndTable();
                }

                ImGui::Separator();

                if (ImGui::TreeNode("Pipeline States"))
                {
                    std::lock_guard lock(g_debugMutex);
                    ImGui::TextUnformatted(g_pipelineDebugText.c_str());
                    ImGui::TreePop();
                }

                ImGui::TreePop();
            }
#endif

            if (ImGui::TreeNode("Devices"))
            {
                if (ImGui::BeginTable("Devices", 2))
                {
                    auto deviceIndex = 0;

                    for (const auto& deviceName : g_interface->getDeviceNames())
                    {
                        ImGui::TableNextColumn();
                        ImGui::Text("Device #%d", deviceIndex++);
                        ImGui::TableNextColumn();
                        ImGui::Text("%s", deviceName.c_str());
                        ImGui::SameLine();
                    }

                    ImGui::EndTable();
                }

                ImGui::TreePop();
            }

            if (ImGui::TreeNode("Features"))
            {
                if (ImGui::BeginTable("Features", 2))
                {
                    IMGUI_GENERIC_ROW("Dynamic Depth Bias", "%s", g_capabilities.dynamicDepthBias ? "Supported" : "Unsupported");
                    IMGUI_GENERIC_ROW("GPU Upload Heap", "%s", g_capabilities.gpuUploadHeap ? "Supported" : "Unsupported");
                    IMGUI_GENERIC_ROW("Hardware Resolve Modes", "%s", g_capabilities.resolveModes ? "Supported" : "Unsupported");
                    IMGUI_GENERIC_ROW("Present Wait", "%s", g_capabilities.presentWait ? "Supported" : "Unsupported");
                    IMGUI_GENERIC_ROW("Triangle Fan", "%s", g_capabilities.triangleFan ? "Supported" : "Unsupported");
                    IMGUI_GENERIC_ROW("Triangle Strip Workaround", "%s", g_triangleStripWorkaround ? "Enabled" : "Disabled");
                    IMGUI_GENERIC_ROW("UMA", "%s", g_capabilities.uma ? "Supported" : "Unsupported");

                    ImGui::EndTable();
                }

                ImGui::TreePop();
            }
        }
    }

#undef IMGUI_GENERIC_ROW

    ImGui::End();
    ImGui::PopFont();

    pFont->Scale = defaultFontScale;
}

static void DrawFPS()
{
    if (!Config::ShowFPS)
        return;

    double time = ImGui::GetTime();
    static double updateTime = time;
    static double fps = 0;
    static double totalDeltaTime = 0.0;
    static uint32_t totalDeltaCount = 0;

    totalDeltaTime += g_presentProfiler.value.load();
    totalDeltaCount++;

    if (time - updateTime >= 1.0f)
    {
        fps = 1000.0 / std::max(totalDeltaTime / static_cast<double>(totalDeltaCount), 1.0);
        updateTime = time;
        totalDeltaTime = 0.0;
        totalDeltaCount = 0;
    }

    auto drawList = ImGui::GetBackgroundDrawList();

    auto fmt = fmt::format("FPS: {:.2f}", fps);
    auto fontSize = Scale(10);
    auto textSize = g_pFntRodin->CalcTextSizeA(fontSize, FLT_MAX, 0, fmt.c_str());

    ImVec2 min = { Scale(40), Scale(30) };
    ImVec2 max = { min.x + std::max(Scale(75), textSize.x + Scale(10)), min.y + Scale(15) };
    ImVec2 textPos = { min.x + Scale(2), CENTRE_TEXT_VERT(min, max, textSize) + Scale(0.2f) };

    drawList->AddRectFilled(min, max, IM_COL32(0, 0, 0, 200));
    drawList->AddText(g_pFntRodin, fontSize, textPos, IM_COL32_WHITE, fmt.c_str());
}

static std::vector<std::function<void()>> g_imguiDrawQueue{};

void Video::EnqueueImGuiDraw(const std::function<void()>& in_rEvent)
{
    g_imguiDrawQueue.push_back(in_rEvent);
}

static void DrawImGui()
{
    if (!ImFontAtlasSnapshot::IsInitialised)
        return;

    ImGui_ImplSDL3_NewFrame();

    auto& io = ImGui::GetIO();
    io.DisplaySize = { static_cast<float>(Video::s_viewportWidth), static_cast<float>(Video::s_viewportHeight) };

    // ImGui doesn't know that we center the screen for specific aspect ratio
    // settings, which causes mouse events to not work correctly. To fix this,
    // we can adjust the mouse events before ImGui processes them.
    uint32_t width = g_swapChain->getWidth();
    uint32_t height = g_swapChain->getHeight();
    float mousePosScaleX = static_cast<float>(width) / static_cast<float>(GameWindow::s_width);
    float mousePosScaleY = static_cast<float>(height) / static_cast<float>(GameWindow::s_height);
    float mousePosOffsetX = (width - Video::s_viewportWidth) / 2.0f;
    float mousePosOffsetY = (height - Video::s_viewportHeight) / 2.0f;
    for (int i = 0; i < io.Ctx->InputEventsQueue.Size; i++)
    {
        auto& e = io.Ctx->InputEventsQueue[i];
        if (e.Type == ImGuiInputEventType_MousePos)
        {
            if (e.MousePos.PosX != -FLT_MAX)
            {
                e.MousePos.PosX *= mousePosScaleX;
                e.MousePos.PosX -= mousePosOffsetX;
            }

            if (e.MousePos.PosY != -FLT_MAX)
            {
                e.MousePos.PosY *= mousePosScaleY;
                e.MousePos.PosY -= mousePosOffsetY;
            }
        }
    }

    const auto pHidManager = HID::GetManager();

    if (const auto pKeyboard = pHidManager->Find(HID::Keyboard::ID))
        pKeyboard->SetActive(!io.WantCaptureKeyboard);

    if (const auto pMouse = pHidManager->Find(HID::Mouse::ID))
        pMouse->SetActive(!io.WantCaptureMouse);

    ImGui::NewFrame();

    ResetImGuiCallbacks();

    UpdateImGuiUtils();
    AchievementMenu::Draw();
    OptionsMenu::Draw();
    InstallerWizard::Draw();
    ButtonWindow::Draw();
    MessageWindow::Draw();
    AchievementOverlay::Draw();
    Fader::Draw();
    BlackBar::Draw();
    CsdModifierManager::DrawDebug();

    for (const auto& rEvent : g_imguiDrawQueue)
        rEvent();

    g_imguiDrawQueue.clear();

    assert(ImGui::GetBackgroundDrawList()->_ClipRectStack.Size == 1 && "Some clip rects were not removed from the stack!");

    DrawFPS();
    DrawProfiler();
    ImGui::Render();

    auto drawData = ImGui::GetDrawData();
    if (drawData->CmdListsCount != 0)
        g_renderQueue.enqueue(RenderCommands::DrawImGui{});
}

static RenderFramebuffer* GetTextureFramebuffer(GuestTexture* texture, uint32_t slice)
{
    auto& framebuffer = texture->framebuffers[slice];
    if (framebuffer == nullptr)
    {
        if (RenderFormatIsDepth(texture->format) && texture->type != ResourceType::ArrayTexture && texture->layerCount > 1)
        {
            // Single-pass stereo: every layer, one per eye.
            RenderFramebufferDesc desc;
            desc.depthAttachment = texture->texture;
            framebuffer = g_device->createFramebuffer(desc);
        }
        else if (RenderFormatIsDepth(texture->format))
        {
            RenderTextureViewDesc viewDesc;
            viewDesc.format = texture->format;
            viewDesc.dimension = texture->viewDimension;
            viewDesc.mipLevels = texture->mipLevels;
            viewDesc.arrayIndex = slice;
            viewDesc.arraySize = 1;
            auto& view = texture->framebufferViews.emplace_back(texture->texture->createTextureView(viewDesc));

            RenderFramebufferDesc desc;
            desc.depthAttachmentView = view.get();
            framebuffer = g_device->createFramebuffer(desc);
        }
        else
        {
            RenderFramebufferDesc desc;
            desc.colorAttachments = const_cast<const RenderTexture**>(&texture->texture);
            desc.colorAttachmentsCount = 1;
            framebuffer = g_device->createFramebuffer(desc);
        }
    }

    return framebuffer.get();
}

static void SetFramebuffer(GuestSurface* renderTarget, GuestSurface* depthStencil, bool settingForClear)
{
    if (settingForClear || g_dirtyStates.renderTargetAndDepthStencil)
    {
        GuestSurface* framebufferContainer = nullptr;
        RenderTexture* framebufferKey = nullptr;

        if (renderTarget != nullptr && depthStencil != nullptr)
        {
            framebufferContainer = depthStencil; // Backbuffer texture changes per frame so we can't use the depth stencil as the key.
            framebufferKey = renderTarget->texture;
        }
        else if (renderTarget != nullptr && depthStencil == nullptr)
        {
            framebufferContainer = renderTarget;
            framebufferKey = renderTarget->texture; // Backbuffer texture changes per frame so we can't assume nullptr for it.
        }
        else if (renderTarget == nullptr && depthStencil != nullptr)
        {
            framebufferContainer = depthStencil;
            framebufferKey = nullptr;
        }

        auto& commandList = g_commandLists[g_frame];

        if (depthStencil != nullptr && depthStencil->sliceTexture != nullptr)
        {
            assert(renderTarget == nullptr && "Rendering to a texture slice only supports depth-only framebuffers.");

            const auto framebuffer = GetTextureFramebuffer(depthStencil->sliceTexture, depthStencil->slice);

            if (g_framebuffer != framebuffer)
            {
                commandList->setFramebuffer(framebuffer);
                g_framebuffer = framebuffer;
            }
        }
        else if (framebufferContainer != nullptr)
        {
            auto& framebuffers = framebufferContainer->variant != nullptr ?
                framebufferContainer->variant->framebuffers : framebufferContainer->framebuffers;

            auto& framebuffer = framebuffers[framebufferKey];

            if (framebuffer == nullptr)
            {
                RenderFramebufferDesc desc;

                if (renderTarget != nullptr)
                {
                    desc.colorAttachments = const_cast<const RenderTexture**>(&renderTarget->texture);
                    desc.colorAttachmentsCount = 1;
                }

                if (depthStencil != nullptr)
                    desc.depthAttachment = depthStencil->texture;

                framebuffer = g_device->createFramebuffer(desc);
            }

            if (g_framebuffer != framebuffer.get())
            {
                commandList->setFramebuffer(framebuffer.get());
                g_framebuffer = framebuffer.get();
            }
        }
        else if (g_framebuffer != nullptr)
        {
            commandList->setFramebuffer(nullptr);
            g_framebuffer = nullptr;
        }

        if (g_framebuffer != nullptr)
        {
            SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.halfPixelOffsetX, 1.0f / static_cast<float>(g_framebuffer->getWidth()));
            SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.halfPixelOffsetY, -1.0f / static_cast<float>(g_framebuffer->getHeight()));
        }

        g_dirtyStates.renderTargetAndDepthStencil = settingForClear;
    }
}

// VR: clears the HUD panel's texture for the frame's first HUD draw.
static void ClearVRHud()
{
    if (g_vrHudUsed)
        return;

    g_vrHudUsed = true;

    AddBarrier(g_vrHudSurface.get(), RenderTextureLayout::COLOR_WRITE);
    FlushBarriers();
    SetFramebuffer(g_vrHudSurface.get(), nullptr, true);
    g_commandLists[g_frame]->clearColor(0, RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
}

static void ProcRenderCommand(const RenderCommands::DrawImGui& args)
{
    // VR: on the HUD panel in frames drawn per eye (once).
    VRDrawRoute route = g_vrHudSurface != nullptr ? VROnImGui() : VRDrawRoute::Draw;

    if (route == VRDrawRoute::Skip)
        return;

    bool hud = route == VRDrawRoute::Hud;
    GuestSurface* target = g_backBuffer;

    if (hud)
    {
        ClearVRHud();
        target = g_vrHudSurface.get();
    }

    // Make sure the backbuffer is the current target.
    AddBarrier(target, RenderTextureLayout::COLOR_WRITE);
    FlushBarriers();
    SetFramebuffer(target, nullptr, hud);

    auto& commandList = g_commandLists[g_frame];
    auto pipeline = g_imPipeline.get();
    auto additivePipeline = hud ? g_imHudAdditivePipeline.get() : g_imAdditivePipeline.get();

    commandList->setGraphicsPipelineLayout(g_imPipelineLayout.get());
    commandList->setPipeline(pipeline);
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 0);
    commandList->setGraphicsDescriptorSet(g_samplerDescriptorSet.get(), 1);

    auto& drawData = *ImGui::GetDrawData();
    SetHostViewport(commandList.get(), RenderViewport(drawData.DisplayPos.x, drawData.DisplayPos.y, drawData.DisplaySize.x, drawData.DisplaySize.y));

    // Single-pass stereo: into each layer of the back buffer (the HUD panel's
    // texture has one).
    uint32_t instanceCount = GetVRHostInstanceCount(target->layerCount);

    ImGuiPushConstants pushConstants{};
    pushConstants.displaySize = drawData.DisplaySize;
    pushConstants.inverseDisplaySize = { 1.0f / drawData.DisplaySize.x, 1.0f / drawData.DisplaySize.y };
    commandList->setGraphicsPushConstants(0, &pushConstants);

    size_t pushConstantRangeMin = ~0;
    size_t pushConstantRangeMax = 0;

    auto setPushConstants = [&](void* destination, const void* source, size_t size)
        {
            bool dirty = memcmp(destination, source, size) != 0;

            memcpy(destination, source, size);

            if (dirty)
            {
                size_t offset = reinterpret_cast<size_t>(destination) - reinterpret_cast<size_t>(&pushConstants);
                pushConstantRangeMin = std::min(pushConstantRangeMin, offset);
                pushConstantRangeMax = std::max(pushConstantRangeMax, offset + size);
            }
        };

    ImRect clipRect{};

    for (int i = 0; i < drawData.CmdListsCount; i++)
    {
        auto& drawList = drawData.CmdLists[i];

        auto vertexBufferAllocation = g_uploadAllocators[g_frame].allocate<false>(drawList->VtxBuffer.Data, drawList->VtxBuffer.Size * sizeof(ImDrawVert), alignof(ImDrawVert));
        auto indexBufferAllocation = g_uploadAllocators[g_frame].allocate<false>(drawList->IdxBuffer.Data, drawList->IdxBuffer.Size * sizeof(uint16_t), alignof(uint16_t));

        const RenderVertexBufferView vertexBufferView(vertexBufferAllocation.buffer->at(vertexBufferAllocation.offset), drawList->VtxBuffer.Size * sizeof(ImDrawVert));
        const RenderInputSlot inputSlot(0, sizeof(ImDrawVert));
        commandList->setVertexBuffers(0, &vertexBufferView, 1, &inputSlot);

        const RenderIndexBufferView indexBufferView(indexBufferAllocation.buffer->at(indexBufferAllocation.offset), drawList->IdxBuffer.Size * sizeof(uint16_t), RenderFormat::R16_UINT);
        commandList->setIndexBuffer(&indexBufferView);

        for (int j = 0; j < drawList->CmdBuffer.Size; j++)
        {
            auto& drawCmd = drawList->CmdBuffer[j];
            if (drawCmd.UserCallback != nullptr)
            {
                auto callbackData = static_cast<const ImGuiCallbackData*>(drawCmd.UserCallbackData);

                switch (static_cast<ImGuiCallback>(reinterpret_cast<size_t>(drawCmd.UserCallback)))
                {
                case ImGuiCallback::SetGradient:
                    setPushConstants(&pushConstants.boundsMin, &callbackData->setGradient, sizeof(callbackData->setGradient));
                    break;
                case ImGuiCallback::SetShaderModifier:
                    setPushConstants(&pushConstants.shaderModifier, &callbackData->setShaderModifier, sizeof(callbackData->setShaderModifier));
                    break;
                case ImGuiCallback::SetOrigin:
                    setPushConstants(&pushConstants.origin, &callbackData->setOrigin, sizeof(callbackData->setOrigin));
                    break;
                case ImGuiCallback::SetScale:
                    setPushConstants(&pushConstants.scale, &callbackData->setScale, sizeof(callbackData->setScale));
                    break;
                case ImGuiCallback::SetMarqueeFade:
                    setPushConstants(&pushConstants.boundsMin, &callbackData->setMarqueeFade, sizeof(callbackData->setMarqueeFade));
                    break;
                case ImGuiCallback::SetOutline:
                    setPushConstants(&pushConstants.outline, &callbackData->setOutline, sizeof(callbackData->setOutline));
                    break;
                case ImGuiCallback::SetProceduralOrigin:
                    setPushConstants(&pushConstants.proceduralOrigin, &callbackData->setProceduralOrigin, sizeof(callbackData->setProceduralOrigin));
                    break;
                case ImGuiCallback::SetAdditive:
                {
                    auto pipelineToSet = callbackData->setAdditive.enabled ? additivePipeline : g_imPipeline.get();
                    if (pipeline != pipelineToSet)
                    {
                        commandList->setPipeline(pipelineToSet);
                        pipeline = pipelineToSet;
                    }
                    break;
                }
                default:
                    assert(false && "Unknown ImGui callback type.");
                    break;
                }
            }
            else
            {
                if (drawCmd.ClipRect.z <= drawCmd.ClipRect.x || drawCmd.ClipRect.w <= drawCmd.ClipRect.y)
                    continue;

                auto texture = static_cast<GuestTexture*>(drawCmd.TextureId);
                uint32_t descriptorIndex = TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D;
                if (texture != nullptr)
                {
                    if (texture->layout != RenderTextureLayout::SHADER_READ)
                    {
                        commandList->barriers(RenderBarrierStage::GRAPHICS | RenderBarrierStage::COPY,
                            RenderTextureBarrier(texture->texture, RenderTextureLayout::SHADER_READ));

                        texture->layout = RenderTextureLayout::SHADER_READ;
                    }

                    descriptorIndex = texture->descriptorIndex;

                    if (texture == ImFontAtlasSnapshot::FontTexture.get())
                        descriptorIndex |= 0x80000000;

                    setPushConstants(&pushConstants.texture2DDescriptorIndex, &descriptorIndex, sizeof(descriptorIndex));
                }

                if (pushConstantRangeMin < pushConstantRangeMax)
                {
                    commandList->setGraphicsPushConstants(0, reinterpret_cast<const uint8_t*>(&pushConstants) + pushConstantRangeMin, pushConstantRangeMin, pushConstantRangeMax - pushConstantRangeMin);
                    pushConstantRangeMin = ~0;
                    pushConstantRangeMax = 0;
                }

                if (memcmp(&clipRect, &drawCmd.ClipRect, sizeof(clipRect)) != 0)
                {
                    SetHostScissor(commandList.get(), RenderRect(static_cast<int32_t>(drawCmd.ClipRect.x), static_cast<int32_t>(drawCmd.ClipRect.y), static_cast<int32_t>(drawCmd.ClipRect.z), static_cast<int32_t>(drawCmd.ClipRect.w)));
                    clipRect = drawCmd.ClipRect;
                }

                commandList->drawIndexedInstanced(drawCmd.ElemCount, instanceCount, drawCmd.IdxOffset, drawCmd.VtxOffset, 0);
            }
        }
    }
}

// We have to check for this to properly handle the following situation:
// 1. Wait on swap chain.
// 2. Create loading thread.
// 3. Loading thread also waits on swap chain.
// 4. Loading thread presents and quits.
// 5. After the loading thread quits, application also presents.
static bool g_pendingWaitOnSwapChain = true;

void Video::WaitOnSwapChain()
{
    if (g_pendingWaitOnSwapChain)
    {
        if (VR::IsActive())
        {
            // The headset paces the game; the poses located here belong to this frame.
            g_presentWaitProfiler.Begin();
            VR::BeginFrame();
            g_presentWaitProfiler.End();
        }
        else if (g_swapChainValid)
        {
            g_presentWaitProfiler.Begin();
            g_swapChain->wait();
            g_presentWaitProfiler.End();
        }

        g_pendingWaitOnSwapChain = false;
    }
}

static std::atomic<bool> g_executedCommandList;

void CreateTextureLocal(Sonicteam::SoX::Graphics::Texture* pTexture, uint32_t width, uint32_t height, uint32_t depth, uint32_t levels, uint32_t usage, uint32_t format, uint32_t pool, uint32_t type)
{
    auto pGuestTexture = static_cast<GuestTexture *>(pTexture->m_pTexture.get());
    auto pGuestTextureNew = CreateTexture(width, height, depth, levels, usage, format, pool, type);

    if (pGuestTexture->sourceSurface != nullptr)
    {
        pGuestTexture->sourceSurface->destinationTextures.erase(pGuestTexture);
        pGuestTexture->sourceSurface = nullptr;
    }

    // Swap host state in place so guest references stay valid, then destroy the old state through the deferred path.
    std::swap(*pGuestTexture, *pGuestTextureNew);
    std::swap(pGuestTexture->refCount, pGuestTextureNew->refCount);
    DestructResource(pGuestTextureNew);

    // Update the texture dimensions
    pTexture->m_Width = width;
    pTexture->m_Height = height;
}

static std::vector<std::pair<stdx::string, boost::shared_ptr<Sonicteam::SoX::Engine::RenderProcess>>> g_renderProcessCache{};

static bool CacheRenderProcess(Sonicteam::SoX::Engine::RenderScheduler* pRenderScheduler, const char* pName)
{
    for (auto& rRenderProcess : pRenderScheduler->m_lRenderProcesses)
    {
        if (rRenderProcess.first != pName)
            continue;

        g_renderProcessCache.push_back(rRenderProcess);

        return true;
    }

    return false;
}

static bool FindRenderProcess(lua50::lua_State* L, const char* pName)
{
    const auto pCallbackData = static_cast<Sonicteam::RenderAction::CallbackData*>(lua50::lua_topointer(L, 1));

    auto it = std::ranges::find_if(g_renderProcessCache, [&](const auto& rRenderProcess)
    {
        return rRenderProcess.first == pName;
    });

    if (it == g_renderProcessCache.end())
        return false;

    // Cache hit, push cached render process to scheduler.
    pCallbackData->pRenderScheduler->m_lRenderProcesses.push_back(*it);

    // Remove cached render process.
    g_renderProcessCache.erase(it);

    return true;
}

using RenderProcessListenerList = Sonicteam::SoX::LinkNode<Sonicteam::SoX::Engine::RenderProcessListener>;

// RenderGE1Particle callback
PPC_FUNC_IMPL(__imp__sub_8260AAB0);
PPC_FUNC(sub_8260AAB0)
{
    const auto L = reinterpret_cast<lua50::lua_State*>(ctx.r3.u32 + base);

    if (FindRenderProcess(L, "GE1Particle"))
    {
        ctx.r3.u32 = 1;
    }
    else
    {
        __imp__sub_8260AAB0(ctx, base);
    }
}

// RenderPostprocess callback
PPC_FUNC_IMPL(__imp__sub_8260ABB0);
PPC_FUNC(sub_8260ABB0)
{
    const auto L = reinterpret_cast<lua50::lua_State*>(ctx.r3.u32 + base);

    if (FindRenderProcess(L, "Postprocess"))
    {
        ctx.r3.u32 = 1;
    }
    else
    {
        __imp__sub_8260ABB0(ctx, base);
    }
}

// RenderSpanverse callback
PPC_FUNC_IMPL(__imp__sub_8260A9D0);
PPC_FUNC(sub_8260A9D0)
{
    const auto L = reinterpret_cast<lua50::lua_State*>(ctx.r3.u32 + base);

    if (FindRenderProcess(L, "Spanverse"))
    {
        ctx.r3.u32 = 1;
    }
    else
    {
        __imp__sub_8260A9D0(ctx, base);
    }
}

void Video::Present()
{
    g_readyForCommands = false;

    g_renderQueue.enqueue(RenderCommands::ExecutePendingStretchRectCommands{});

    DrawImGui();

    if (VR::IsActive())
    {
        // Frames presented without DocMarathonState::Update (the installer, or
        // the loading thread) begin their headset frame here.
        VR::BeginFrame();
        VR::AcquireImages(g_vrImages);
    }

    g_renderQueue.enqueue(RenderCommands::ExecuteCommandList{});

    g_executeWaitProfiler.Begin();
    g_executedCommandList.wait(false);
    g_executeWaitProfiler.End();
    g_executedCommandList = false;

    // Exclude GPU waits from CPU frame time
    g_cpuFrameProfiler.Pause();

    // The copy into the headset image has been submitted; hand it to the compositor.
    bool pacedByVR = false;
    if (VR::IsActive())
    {
        pacedByVR = VR::EndFrame(g_vrFrameResult);
        g_vrImages = {};
    }

    if (g_swapChainValid)
    {
        // In VR the headset paces the game; the window never waits.
        if (!VR::IsActive())
            WaitOnSwapChain();

        RenderCommandSemaphore* signalSemaphores[] = { g_renderSemaphores[g_backBufferIndex].get() };
        g_swapChainValid = g_swapChain->present(g_backBufferIndex, signalSemaphores, std::size(signalSemaphores));
    }

    g_pendingWaitOnSwapChain = true;

    g_frame = g_nextFrame;
    g_nextFrame = (g_frame + 1) % NUM_FRAMES;

    double gpuWaitMs = 0.0;

    if (g_commandListStates[g_frame])
    {
        g_frameFenceProfiler.Begin();
        g_queue->waitForCommandFence(g_commandFences[g_frame].get());
        g_frameFenceProfiler.End();
        gpuWaitMs = g_frameFenceProfiler.value;
        g_commandListStates[g_frame] = false;

        // Update the GPU profiler with the results from the timestamps of the frame.
        g_queryPools[g_frame]->queryResults();
        const uint64_t *frameTimestamps = g_queryPools[g_frame]->getResults();
        g_gpuFrameProfiler.Set(static_cast<double>(frameTimestamps[1] - frameTimestamps[0]) / 1000000.0);
    }

    g_dirtyStates = DirtyStates(true);
    g_uploadAllocators[g_frame].reset();
    ResetIntermediaryUploadAllocator();
    g_triangleFanIndexData.reset();
    g_quadIndexData.reset();

    // VR: a new headset resolution ([VR] VRRenderScale) replaces the headset's
    // images once the GPU is done with the old ones, and the game's screen
    // follows its pixel count.
    if (VR::IsActive() && VR::IsRenderScalePending())
    {
        WaitForGPU();

        if (VR::ApplyRenderScale())
        {
            s_needsResize = true;
            ComputeViewportDimensions();
        }
    }

    CheckSwapChain();

    // Resizing is deferred on loading screens.
    // This prevents minimising from also requesting
    // a resize, which breaks the loading screens.
    if (s_needsResize && !App::s_isLoading)
        s_needsResize = !Resize(s_viewportWidth, s_viewportHeight);

    g_renderQueue.enqueue(RenderCommands::BeginCommandList{});

    // While the headset paces the frames (at 60 a second, in its own cycles),
    // the desktop limiter would only fight its clock; it caps the frames the
    // headset does not pace.
    if (!pacedByVR && Config::FPS >= FPS_MIN && Config::FPS < FPS_MAX)
    {
        using namespace std::chrono_literals;

        static std::chrono::steady_clock::time_point s_next;

        auto now = std::chrono::steady_clock::now();

        if (now < s_next)
        {
            std::this_thread::sleep_for(std::chrono::floor<std::chrono::milliseconds>(s_next - now - 2ms));

            while ((now = std::chrono::steady_clock::now()) < s_next)
                std::this_thread::yield();
        }
        else
        {
            s_next = now;
        }

        s_next += 1000000000ns / Config::FPS;
    }

    g_cpuFrameProfiler.Resume();
    g_presentProfiler.Reset();

    // VR: the frame's timings, for the log (from the second present: the first
    // has no previous one). Flat, the wait for the headset is the window's,
    // and the time otherwise busy includes the FPS limiter.
    static bool s_presentedBefore;
    bool presentedBefore = std::exchange(s_presentedBefore, true);

    if (Config::VRDiagnostics && presentedBefore)
    {
        VRFrameTimings timings = g_renderFrameTimings;
        timings.gameFrame = g_presentProfiler.value;
        timings.headsetWait = g_presentWaitProfiler.value;
        timings.renderThreadWait = g_executeWaitProfiler.value;
        timings.gpuWait = gpuWaitMs;
        timings.gpu = g_gpuFrameProfiler.value;
        VRNoteFrameTimings(timings);
    }
}

void Video::BeginCpuFrame()
{
    g_cpuFrameProfiler.Begin();
}

void Video::EndCpuFrame()
{
    g_cpuFrameProfiler.End();
}

const std::map<std::string, BufferInfo> g_bufferInfo
{
    { "framebuffer0",       { 0, 4 } },
    { "framebuffer1",       { 0, 0 } },
    { "framebuffer_1_4_0",  { 3, 2 } },
    { "framebuffer_1_4_1",  { 0, 2 } },
    { "framebuffer_1_8_0",  { 3, 2 } },
    { "framebuffer_1_8_1",  { 0, 2 } },
    { "framebuffer_1_16_0", { 3, 2 } },
    { "framebuffer_1_16_1", { 0, 2 } },
    { "framebuffer_1_32_0", { 3, 2 } },
    { "framebuffer_1_32_1", { 0, 2 } },
    { "depthstencil_1_4",   { 6, 0 } }
};

static xxHashMap<std::pair<RenderTargetType, Sonicteam::SoX::RefSharedPointer<Sonicteam::MyTexture>>> g_renderTargetCache{};

void CacheRenderTarget(std::string_view name, RenderTargetType type, Sonicteam::SoX::RefSharedPointer<Sonicteam::MyTexture> spRenderTarget)
{
    g_renderTargetCache[HashStr(name)] = std::make_pair(type, spRenderTarget);
}

bool Video::RestoreCachedRenderTarget(std::string_view name, const RenderTargetType type)
{
    const auto pApp = App::s_pApp;

    if (!pApp)
        return false;

    const auto pDoc = pApp->m_pDoc.get();

    if (!pDoc)
        return false;

    const auto pRenderTargetContainer = pDoc->m_pRenderTargetContainer.get();

    if (!pRenderTargetContainer)
        return false;

    const auto restoreRenderTarget = [&](auto& in_rRenderTargets) -> bool
    {
        const auto pRenderTarget = FindHash(g_renderTargetCache, HashStr(name));

        if (!pRenderTarget)
            return false;

        in_rRenderTargets.insert(std::make_pair(stdx::string(name.data()), pRenderTarget->second));

        // This is now owned by RenderTargetContainer.
        pRenderTarget->second.reset();

        return true;
    };

    switch (type)
    {
        case RenderTargetType::FrameBuffer:
            return restoreRenderTarget(pRenderTargetContainer->m_FrameBufferTextures);

        case RenderTargetType::PostEffect:
            return restoreRenderTarget(pRenderTargetContainer->m_PostEffectTextures);

        case RenderTargetType::PostEffectAfter:
            return restoreRenderTarget(pRenderTargetContainer->m_PostEffectAfterTextures);
    }

    return false;
}

bool Video::Resize(uint32_t width, uint32_t height)
{
    const auto pApp = App::s_pApp;

    if (!pApp)
        return false;

    const auto pDoc = pApp->m_pDoc.get();
    const auto pResourceManager = Sonicteam::SoX::ResourceManager::GetInstance();
    const auto pTextureMgr = Sonicteam::SoX::Graphics::TextureMgr::GetInstance();

    if (!pDoc || !pResourceManager || !pTextureMgr)
        return false;

    const auto pRenderTargetContainer = pDoc->m_pRenderTargetContainer.get();
    const auto pMyGraphicsDevice = pDoc->m_pMyGraphicsDevice.get();

    if (!pRenderTargetContainer || !pMyGraphicsDevice)
        return false;

    const auto internalSize = RenderResolution::GetInternalSize();

    if (!internalSize.Width || !internalSize.Height)
    {
        LOGN_ERROR("Attempting to resize buffers to 0x0.");
        return false;
    }

    if (g_backBuffer && g_backBuffer != pApp->m_pBackBufferSurface.get())
        g_backBuffer->Release();

    if (g_depthStencil && g_depthStencil != pApp->m_pDepthStencilSurface.get())
        g_depthStencil->Release();

    auto& rDeviceInfo = pApp->m_DeviceInfo;

    auto surfaceParams = D3DXBSURFACE_PARAMETERS(0, 0, 0);
    const auto surfaceBase = static_cast<uint32_t>(internalSize.Height * 1.155555555555556); // 720p: 0x340

    // Recreate main buffers.
    ReleaseResource(static_cast<GuestTexture*>(pApp->m_pFrontBufferTexture.get()));
    pApp->m_pFrontBufferTexture = CreateTexture(width, height, 1, 1, 1, D3DFMT_LE_X8R8G8B8, 0, 3);
    ReleaseResource(static_cast<GuestSurface*>(pApp->m_pBackBufferSurface.get()));
    pApp->m_pBackBufferSurface = CreateSurface(width, height, D3DFMT_A8R8G8B8, 0, reinterpret_cast<GuestSurfaceCreateParams*>(&surfaceParams));

    rDeviceInfo.SurfaceParamsA = surfaceParams;
    surfaceParams.Base = surfaceParams.Base + surfaceBase;

    ReleaseResource(static_cast<GuestSurface*>(pApp->m_pDepthStencilSurface.get()));
    pApp->m_pDepthStencilSurface = CreateSurface(internalSize.Width, internalSize.Height, D3DFMT_D24FS8, 0, reinterpret_cast<GuestSurfaceCreateParams*>(&surfaceParams));

    rDeviceInfo.SurfaceParamsB = surfaceParams;
    rDeviceInfo.SurfaceParamsC = rDeviceInfo.SurfaceParamsB;
    rDeviceInfo.SurfaceParamsC.Base = rDeviceInfo.SurfaceParamsB.Base + surfaceBase;

    ReleaseResource(static_cast<GuestSurface*>(pApp->m_pColorTile2x.get()));
    pApp->m_pColorTile2x = CreateSurface(internalSize.Width, internalSize.Height, D3DFMT_A16B16G16R16F_2, 1, reinterpret_cast<GuestSurfaceCreateParams*>(&surfaceParams));
    ReleaseResource(static_cast<GuestSurface*>(pApp->m_pDepthTile2x.get()));
    pApp->m_pDepthTile2x = CreateSurface(internalSize.Width, internalSize.Height, D3DFMT_D24FS8, 1, reinterpret_cast<GuestSurfaceCreateParams*>(&surfaceParams));

    ReleaseResource(static_cast<GuestSurface*>(pApp->m_pColorTile4x.get()));
    pApp->m_pColorTile4x = CreateSurface(internalSize.Width, internalSize.Height, D3DFMT_A16B16G16R16F_2, 2, reinterpret_cast<GuestSurfaceCreateParams*>(&surfaceParams));
    ReleaseResource(static_cast<GuestSurface*>(pApp->m_pDepthTile4x.get()));
    pApp->m_pDepthTile4x = CreateSurface(internalSize.Width, internalSize.Height, D3DFMT_D24FS8, 2, reinterpret_cast<GuestSurfaceCreateParams*>(&surfaceParams));

    // Viewport is reset here because we're using the game's backbuffer directly.
    SetRenderTarget(static_cast<GuestDevice*>(pApp->m_pDevice.get()), 0, static_cast<GuestSurface*>(pApp->m_pBackBufferSurface.get()));
    SetDepthStencilSurface(static_cast<GuestDevice*>(pApp->m_pDevice.get()), static_cast<GuestSurface*>(pApp->m_pDepthStencilSurface.get()));

    g_backBuffer = static_cast<GuestSurface*>(pApp->m_pBackBufferSurface.get());
    g_depthStencil = static_cast<GuestSurface*>(pApp->m_pDepthStencilSurface.get());

    g_backBuffer->format = BACKBUFFER_FORMAT;

    rDeviceInfo.PresentParameters.BackBufferWidth = width;
    rDeviceInfo.PresentParameters.BackBufferHeight = height;
    rDeviceInfo.pColorTile2x = pApp->m_pColorTile2x;
    rDeviceInfo.pDepthTile2x = pApp->m_pDepthTile2x;
    rDeviceInfo.pColorTile4x = pApp->m_pColorTile4x;
    rDeviceInfo.pDepthTile4x = pApp->m_pDepthTile4x;

    pMyGraphicsDevice->m_SurfaceParamsA = rDeviceInfo.SurfaceParamsA;
    pMyGraphicsDevice->m_SurfaceParamsB = rDeviceInfo.SurfaceParamsB;
    pMyGraphicsDevice->m_SurfaceParamsC = rDeviceInfo.SurfaceParamsC;

    const auto setSurface = [&](Sonicteam::SoX::Graphics::Surface* pSurface, GuestSurface* pGuestSurface)
    {
        if (!pSurface)
            return;

        GuestToHostFunction<void>(sub_82593038, pSurface, pGuestSurface);
    };

    setSurface(pMyGraphicsDevice->m_spBackBufferSurface.get(), static_cast<GuestSurface*>(pApp->m_pBackBufferSurface.get()));
    setSurface(pMyGraphicsDevice->m_spDepthStencilSurface.get(), static_cast<GuestSurface*>(pApp->m_pDepthStencilSurface.get()));
    setSurface(pMyGraphicsDevice->m_spColorTile2x.get(), static_cast<GuestSurface*>(pApp->m_pColorTile2x.get()));
    setSurface(pMyGraphicsDevice->m_spDepthTile2x.get(), static_cast<GuestSurface*>(pApp->m_pDepthTile2x.get()));
    setSurface(pMyGraphicsDevice->m_spColorTile4x.get(), static_cast<GuestSurface*>(pApp->m_pColorTile4x.get()));
    setSurface(pMyGraphicsDevice->m_spDepthTile4x.get(), static_cast<GuestSurface*>(pApp->m_pDepthTile4x.get()));

    // Refresh graphics device and configure FBO surfaces.
    GuestToHostFunction<void>(sub_82637418, pMyGraphicsDevice);
    GuestToHostFunction<void>(sub_825BAE48, pMyGraphicsDevice->m_spFrameBufferObject.get(), 0, &pMyGraphicsDevice->m_spBackBufferSurface);
    GuestToHostFunction<void>(sub_825BAEB8, pMyGraphicsDevice->m_spFrameBufferObject.get(), &pMyGraphicsDevice->m_spDepthStencilSurface);

    struct FormatConfig
    {
        be<GuestFormat> SurfaceFormat;
        be<GuestFormat> TextureFormat;
        be<uint32_t> Usage;
    };

    const auto pFormatConfigs = reinterpret_cast<FormatConfig*>(g_memory.base + 0x82B7BD20);

    const auto getSurfaceParams = [&](uint32_t index, uint32_t flags) -> D3DXBSURFACE_PARAMETERS*
    {
        if (pFormatConfigs[index].Usage != 1 || (flags & 1) != 0)
            return &pMyGraphicsDevice->m_SurfaceParamsB;

        return (flags & 2) == 0
            ? &pMyGraphicsDevice->m_SurfaceParamsA
            : &pMyGraphicsDevice->m_SurfaceParamsC;
    };

    // Update depth stencil surfaces.
    for (auto& rSurface : pRenderTargetContainer->m_DepthStencilSurfaces)
    {
        const auto pSurfaceName = rSurface.first.c_str();

        if (!g_bufferInfo.contains(pSurfaceName))
            continue;

        const auto& rBufferInfo = g_bufferInfo.at(pSurfaceName);
        const auto size = *RenderResolution::FindBufferSize(pSurfaceName, nullptr);

        auto pSurfaceParams = getSurfaceParams(rBufferInfo.Index, rBufferInfo.Flags);
        auto pNewSurface = CreateSurface(size.Width, size.Height, pFormatConfigs[rBufferInfo.Index].SurfaceFormat, 0, reinterpret_cast<GuestSurfaceCreateParams*>(pSurfaceParams));

        GuestToHostFunction<void>(sub_82592E98, rSurface.second.get(), pNewSurface, size.Width, size.Height);
    }

    // Update frame buffer textures.
    for (auto& rTexture : pRenderTargetContainer->m_FrameBufferTextures)
    {
        const auto pTextureName = rTexture.first.c_str();

        if (!g_bufferInfo.contains(pTextureName))
            continue;

        const auto& rBufferInfo = g_bufferInfo.at(pTextureName);
        const auto size = *RenderResolution::FindBufferSize(pTextureName, nullptr);

        CreateTextureLocal(rTexture.second.get(), size.Width, size.Height, 1, 1, pFormatConfigs[rBufferInfo.Index].Usage, pFormatConfigs[rBufferInfo.Index].TextureFormat, 0, 3);

        const auto surfaceFormatIndex = (rBufferInfo.Flags & 4) == 0
            ? rBufferInfo.Index
            : 3;

        auto pSurfaceParams = getSurfaceParams(surfaceFormatIndex, rBufferInfo.Flags);
        auto pNewSurface = CreateSurface(size.Width, size.Height, pFormatConfigs[surfaceFormatIndex].SurfaceFormat, 0, reinterpret_cast<GuestSurfaceCreateParams*>(pSurfaceParams));

        GuestToHostFunction<void>(sub_82592E98, rTexture.second->m_Surfaces[0].get(), pNewSurface, size.Width, size.Height);
    }

    // Clear post-process buffers.
    pRenderTargetContainer->m_DepthStencil256xSurfaces.clear();
    pRenderTargetContainer->m_PostEffectAfterTextures.clear();

    for (const auto& [rName, rTexture] : pRenderTargetContainer->m_PostEffectTextures)
    {
        if (rName != "csm")
            continue;

        const auto csmBufferSize = RenderResolution::FindBufferSize("csm", nullptr);

        // Cache shadow map if it doesn't need resizing.
        // Recreating the shadow map buffers takes the most amount of time on resize.
        if (csmBufferSize.has_value() && rTexture->m_Width == csmBufferSize->Width && rTexture->m_Height == csmBufferSize->Height)
        {
            CacheRenderTarget("csm", RenderTargetType::PostEffect, std::move(rTexture));
            s_needsShadowMapResize = false;
            break;
        }

        s_needsShadowMapResize = true;
        break;
    }

    pRenderTargetContainer->m_PostEffectTextures.clear();

    Sonicteam::HUDRaderMap* pHUDRaderMap{};
    Sonicteam::Enemy::FigureFirstMefiress* pFirstMefiress{};

    const auto pGame = pApp->GetGame();
    auto& rTextureResources = pResourceManager->m_Resources[pTextureMgr->m_ID];

    if (pGame && rTextureResources.find("radermap") != rTextureResources.end())
    {
        if (const auto pPopupScreenTask = pGame->m_rPopupScreenTask.m_pRef)
        {
            pHUDRaderMap = pPopupScreenTask->GetHUDPopupScreen<Sonicteam::HUDRaderMap>();

            // Release "radermap" textures.
            pHUDRaderMap->m_pMainTexture.reset();
            pHUDRaderMap->m_pMaskTexture.reset();
        }
    }

    for (auto& rRenderProcess : pDoc->m_pRenderScheduler->m_lRenderProcesses)
    {
        for (auto& rNode : rRenderProcess.second.get()->m_Listeners)
        {
            const auto pListener = static_cast<Sonicteam::Enemy::FigureFirstMefiress::MyRenderProcessListener*>(rNode.m_pData.get());

            if (pListener->m_pVftable.ptr == 0x820226C0) // MyRenderProcessListener::`vftable'
                pFirstMefiress = pListener->m_pFigure.get();
        }
    }

    if (pFirstMefiress)
        pFirstMefiress->m_spUserTexture.reset();

    const auto sfxMatrices1 = pDoc->m_pSFXAgent->m_aSFXMatrices1;
    const auto sfxMatrices2 = pDoc->m_pSFXAgent->m_aSFXMatrices2;
    pDoc->m_pSFXAgent->m_aSFXMatrices1 = nullptr;
    pDoc->m_pSFXAgent->m_aSFXMatrices2 = nullptr;

    // Cache render processes.
    CacheRenderProcess(pDoc->m_pRenderScheduler, "GE1Particle");
    CacheRenderProcess(pDoc->m_pRenderScheduler, "Postprocess");
    CacheRenderProcess(pDoc->m_pRenderScheduler, "Spanverse");

    std::vector<std::pair<std::string, RenderProcessListenerList*>> detachedListeners{};

    for (auto& rRenderProcess : pDoc->m_pRenderScheduler->m_lRenderProcesses)
    {
        auto& rListeners = rRenderProcess.second.get()->m_Listeners;

        if (rListeners.empty())
            continue;

        const auto pDetached = g_userHeap.AllocPhysical<RenderProcessListenerList>();
        pDetached->m_pPrev = pDetached;
        pDetached->m_pNext = pDetached;

        pDetached->splice_front(rListeners);
        detachedListeners.emplace_back(rRenderProcess.first.c_str(), pDetached);
    }

    // Reload current render script.
    GuestToHostFunction<void>(sub_8260DF88, pDoc, Sonicteam::Globals::ms_pCurrentRenderScript, pGame ? pGame->m_Screens.size() : 1);

    // Allow shadow maps to be created by the next render script.
    s_needsShadowMapResize = true;

    // Drop cached render processes, no longer needed after reloading render script.
    g_renderProcessCache.clear();

    // Reattach listeners to the render processes recreated by the Lua script reload.
    for (auto& [name, pDetached] : detachedListeners)
    {
        for (auto& rRenderProcess : pDoc->m_pRenderScheduler->m_lRenderProcesses)
        {
            if (rRenderProcess.first != name.c_str())
                continue;

            rRenderProcess.second.get()->m_Listeners.splice_front(*pDetached);
            break;
        }

        // Listeners whose render process wasn't recreated are left unlinked.
        pDetached->clear();
        g_userHeap.Free(pDetached);
    }

    if (pDoc->m_pSFXAgent->m_aSFXMatrices1)
        Guest_Delete(pDoc->m_pSFXAgent->m_aSFXMatrices1->GetArray());

    if (pDoc->m_pSFXAgent->m_aSFXMatrices2)
        Guest_Delete(pDoc->m_pSFXAgent->m_aSFXMatrices2->GetArray());

    pDoc->m_pSFXAgent->m_aSFXMatrices1 = sfxMatrices1;
    pDoc->m_pSFXAgent->m_aSFXMatrices2 = sfxMatrices2;

    if (pHUDRaderMap)
    {
        const auto setTexture = [&](const char* pName, auto* spTexture)
        {
            if (auto it = rTextureResources.find(pName); it != rTextureResources.end())
                *spTexture = reinterpret_cast<Sonicteam::MyTexture*>(it->second.get());
        };

        // Set new "radermap" textures after Lua script reload.
        setTexture("radermap", &pHUDRaderMap->m_pMainTexture);
        setTexture("radermap_mask", &pHUDRaderMap->m_pMaskTexture);
    }

    if (pFirstMefiress)
    {
        if (auto it = rTextureResources.find("user0"); it != rTextureResources.end())
            pFirstMefiress->m_spUserTexture = reinterpret_cast<Sonicteam::MyTexture*>(it->second.get());
    }

    return true;
}

static void SetRootDescriptor(const UploadAllocation& allocation, size_t index)
{
    auto& commandList = g_commandLists[g_frame];

    if (g_backend != Backend::D3D12)
        commandList->setGraphicsPushConstants(0, &allocation.deviceAddress, 8 * index, 8);
    else
        commandList->setGraphicsRootDescriptor(allocation.buffer->at(allocation.offset), index);
}

static float ComputeGammaCorrection()
{
    float offset = (Config::Brightness - 0.5f) * 1.2f;
    return 1.0f / std::clamp(0.85f + offset, 0.1f, 4.0f);
}

// VR: stretches the game's picture (or, hud, the HUD panel's texture) over the
// output texture, gamma-corrected, and copies it into a headset image (when
// there is one). layer: the picture's layer, in single-pass stereo the eye's.
static void OutputVRImage(RenderTexture* target, bool hud = false, uint32_t layer = 0)
{
    auto& commandList = g_commandLists[g_frame];
    GuestSurface* source = hud ? g_vrHudSurface.get() : g_backBuffer;

    struct
    {
        float gamma;
        uint32_t textureDescriptorIndex;
        float inverseOutputSize[2];
        uint32_t layer;
    } constants;

    constants.gamma = ComputeGammaCorrection();
    constants.textureDescriptorIndex = hud ? g_vrHudSurface->descriptorIndex : g_intermediaryBackBufferTextureDescriptorIndex;
    constants.inverseOutputSize[0] = 1.0f / float(g_vrOutputTextureWidth);
    constants.inverseOutputSize[1] = 1.0f / float(g_vrOutputTextureHeight);
    constants.layer = layer;

    RenderTextureBarrier outputBarriers[] =
    {
        RenderTextureBarrier(source->texture, RenderTextureLayout::SHADER_READ),
        RenderTextureBarrier(g_vrOutputTexture.get(), RenderTextureLayout::COLOR_WRITE)
    };

    commandList->barriers(RenderBarrierStage::GRAPHICS, outputBarriers, std::size(outputBarriers));
    commandList->setGraphicsPipelineLayout(g_pipelineLayout.get());
    commandList->setPipeline(hud ? g_vrHudOutputPipeline.get() : g_vrOutputPipeline.get());
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 0);
    commandList->setGraphicsDescriptorSet(g_samplerDescriptorSet.get(), 3);
    SetRootDescriptor(g_uploadAllocators[g_frame].allocate<false>(&constants, sizeof(constants), 0x100), 2);
    commandList->setFramebuffer(g_vrOutputFramebuffer.get());
    SetHostViewport(commandList.get(), RenderViewport(0.0f, 0.0f, float(g_vrOutputTextureWidth), float(g_vrOutputTextureHeight)));
    SetHostScissor(commandList.get(), RenderRect(0, 0, g_vrOutputTextureWidth, g_vrOutputTextureHeight));
    commandList->drawInstanced(3, 1, 0, 0);

    if (target != nullptr)
    {
        // The swapchain image is the sRGB sibling of the output texture's format,
        // so the compositor decodes the gamma-encoded bytes as such.
        RenderTextureBarrier copyBarriers[] =
        {
            RenderTextureBarrier(g_vrOutputTexture.get(), RenderTextureLayout::COPY_SOURCE),
            RenderTextureBarrier(target, RenderTextureLayout::COPY_DEST)
        };

        commandList->barriers(RenderBarrierStage::COPY, copyBarriers, std::size(copyBarriers));
        commandList->copyTexture(target, g_vrOutputTexture.get());

        // OpenXR requires the image back in the render target state on release.
        commandList->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(target, RenderTextureLayout::COLOR_WRITE));
    }

    // The source was transitioned outside its layout tracking.
    source->layout = RenderTextureLayout::UNKNOWN;
}

// VR: lays the HUD panel's texture back over the back buffer, as the game
// would have drawn it there: in frames the headset shows flat, and in
// [VR] VRDebugReplay's desktop test.
static void CompositeVRHud()
{
    if (!g_vrHudUsed)
        return;

    auto& commandList = g_commandLists[g_frame];
    uint32_t width = g_backBuffer->width;
    uint32_t height = g_backBuffer->height;

    AddBarrier(g_vrHudSurface.get(), RenderTextureLayout::SHADER_READ);
    AddBarrier(g_backBuffer, RenderTextureLayout::COLOR_WRITE);
    FlushBarriers();
    SetFramebuffer(g_backBuffer, nullptr, true);

    commandList->setGraphicsPipelineLayout(g_pipelineLayout.get());
    commandList->setPipeline(g_vrHudCompositePipeline.get());
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 0);
    SetHostViewport(commandList.get(), RenderViewport(0.0f, 0.0f, float(width), float(height)));
    SetHostScissor(commandList.get(), RenderRect(0, 0, width, height));
    commandList->setGraphicsPushConstants(0, &g_vrHudSurface->descriptorIndex, 0, sizeof(uint32_t));
    commandList->drawInstanced(3, GetVRHostInstanceCount(g_backBuffer->layerCount), 0, 0);

    g_dirtyStates.pipelineState = true;
    g_dirtyStates.viewport = true;
    g_dirtyStates.scissorRect = true;
}

// Rotates v by the inverse of the unit quaternion q (x, y, z, w).
static void RotateByInverseQuaternion(const float q[4], const float v[3], float out[3])
{
    float x = -q[0];
    float y = -q[1];
    float z = -q[2];
    float w = q[3];

    // out = v + w * t + u x t, with t = 2 * (u x v) and u the vector part.
    float tx = 2.0f * (y * v[2] - z * v[1]);
    float ty = 2.0f * (z * v[0] - x * v[2]);
    float tz = 2.0f * (x * v[1] - y * v[0]);
    out[0] = v[0] + w * tx + (y * tz - z * ty);
    out[1] = v[1] + w * ty + (z * tx - x * tz);
    out[2] = v[2] + w * tz + (x * ty - y * tx);
}

// VR: scales the output texture into the window. Follows OutputVRImage, whose
// pipeline layout and descriptors it uses. eye: in immersive frames, the view
// the output texture's picture was drawn with (the left eye's); the HUD panel,
// when the frame drew one, is then laid over the picture where that eye sees it.
static void MirrorVROutput(const VRViews::Eye* eye = nullptr)
{
    if (!g_swapChainValid)
        return;

    auto& commandList = g_commandLists[g_frame];
    auto swapChainTexture = g_swapChain->getTexture(g_backBufferIndex);
    uint32_t windowWidth = g_swapChain->getWidth();
    uint32_t windowHeight = g_swapChain->getHeight();

    struct
    {
        uint32_t textureDescriptorIndex;
        uint32_t hudDescriptorIndex;
        float gamma;
        uint32_t hudEnabled;
        float destinationRect[4];
        float eyeTangents[4];
        float hudCenter[4];
        float hudRight[4];
        float hudUp[4];
        float hudSize[2];
    } mirrorConstants = {};

    // Fit the picture into the window, keeping its aspect ratio.
    float scale = std::min(float(windowWidth) / float(g_vrOutputTextureWidth), float(windowHeight) / float(g_vrOutputTextureHeight));
    float mirrorWidth = float(g_vrOutputTextureWidth) * scale;
    float mirrorHeight = float(g_vrOutputTextureHeight) * scale;
    mirrorConstants.textureDescriptorIndex = g_vrOutputTextureDescriptorIndex;
    mirrorConstants.destinationRect[0] = (float(windowWidth) - mirrorWidth) * 0.5f;
    mirrorConstants.destinationRect[1] = (float(windowHeight) - mirrorHeight) * 0.5f;
    mirrorConstants.destinationRect[2] = mirrorWidth;
    mirrorConstants.destinationRect[3] = mirrorHeight;

    bool hud = eye != nullptr && g_vrHudUsed;
    if (hud)
    {
        // The panel as VR::EndFrame places it: in the space of the recentred
        // head (the views' space, in metres), VRHudDistance straight ahead at
        // its height, VRHudWidth wide, in the shape of the game's screen. The
        // shader works in the eye's space, looking down -z with +y up.
        float distance = std::max(0.25f, Config::VRHudDistance.Value);
        float width = std::max(0.1f, Config::VRHudWidth.Value);
        float height = width / std::clamp(g_vrFrameResult.screenAspectRatio, 0.25f, 4.0f);
        float center[3] = { -eye->position[0], -eye->position[1], -distance - eye->position[2] };
        float right[3] = { 0.5f * width, 0.0f, 0.0f };
        float up[3] = { 0.0f, 0.5f * height, 0.0f };
        RotateByInverseQuaternion(eye->orientation, center, mirrorConstants.hudCenter);
        RotateByInverseQuaternion(eye->orientation, right, mirrorConstants.hudRight);
        RotateByInverseQuaternion(eye->orientation, up, mirrorConstants.hudUp);

        // The picture spans the eye's view: its left and top edges' tangents,
        // and their spans across it.
        float tangentLeft = tanf(eye->angleLeft);
        float tangentUp = tanf(eye->angleUp);
        mirrorConstants.eyeTangents[0] = tangentLeft;
        mirrorConstants.eyeTangents[1] = tangentUp;
        mirrorConstants.eyeTangents[2] = tanf(eye->angleRight) - tangentLeft;
        mirrorConstants.eyeTangents[3] = tanf(eye->angleDown) - tangentUp;

        mirrorConstants.hudEnabled = 1;
        mirrorConstants.hudDescriptorIndex = g_vrHudSurface->descriptorIndex;
        mirrorConstants.gamma = ComputeGammaCorrection();
        mirrorConstants.hudSize[0] = float(g_vrHudSurface->width);
        mirrorConstants.hudSize[1] = float(g_vrHudSurface->height);
    }

    auto& framebuffer = g_backBuffer->framebuffers[swapChainTexture];
    if (!framebuffer)
    {
        RenderFramebufferDesc desc;
        desc.colorAttachments = const_cast<const RenderTexture**>(&swapChainTexture);
        desc.colorAttachmentsCount = 1;
        framebuffer = g_device->createFramebuffer(desc);
    }

    RenderTextureBarrier mirrorBarriers[] =
    {
        RenderTextureBarrier(g_vrOutputTexture.get(), RenderTextureLayout::SHADER_READ),
        RenderTextureBarrier(swapChainTexture, RenderTextureLayout::COLOR_WRITE),
        RenderTextureBarrier(hud ? g_vrHudSurface->texture : nullptr, RenderTextureLayout::SHADER_READ)
    };

    commandList->barriers(RenderBarrierStage::GRAPHICS, mirrorBarriers, hud ? 3 : 2);
    commandList->setPipeline(g_vrMirrorPipeline.get());
    SetRootDescriptor(g_uploadAllocators[g_frame].allocate<false>(&mirrorConstants, sizeof(mirrorConstants), 0x100), 2);
    commandList->setFramebuffer(framebuffer.get());
    SetHostViewport(commandList.get(), RenderViewport(0.0f, 0.0f, float(windowWidth), float(windowHeight)));
    SetHostScissor(commandList.get(), RenderRect(0, 0, windowWidth, windowHeight));
    commandList->drawInstanced(3, 1, 0, 0);
    commandList->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(swapChainTexture, RenderTextureLayout::PRESENT));

    // The HUD texture was transitioned outside its layout tracking.
    if (hud)
        g_vrHudSurface->layout = RenderTextureLayout::UNKNOWN;
}

// VR stereo: the render thread's state as the frame began (BeginCommandList),
// which the right eye's replay starts from. The textures' layouts and the
// surfaces' copies are not part of it: they follow the commands, and the
// frame ends with its copies made (ExecutePendingStretchRectCommands).
struct VRFrameStartState
{
    GuestSurface* renderTarget = nullptr;
    GuestSurface* depthStencil = nullptr;
    RenderViewport viewport;
    PipelineState pipelineState;
    int32_t depthBias = 0;
    float slopeScaledDepthBias = 0.0f;
    uint32_t vertexShaderConstants[std::size(g_vertexShaderConstants)]{};
    uint32_t pixelShaderConstants[std::size(g_pixelShaderConstants)]{};
    SharedConstants sharedConstants;
    GuestTexture* textures[std::size(g_textures)]{};
    RenderSamplerDesc samplerDescs[std::size(g_samplerDescs)];
    bool scissorTestEnable = false;
    RenderRect scissorRect;
    RenderVertexBufferView vertexBufferViews[std::size(g_vertexBufferViews)];
    RenderInputSlot inputSlots[std::size(g_inputSlots)];
    RenderIndexBufferView indexBufferView;
    std::vector<SurfaceVariantClearState> variantClears;
};

static VRFrameStartState g_vrFrameStart;

static void SnapshotVRFrameStart()
{
    auto& s = g_vrFrameStart;
    s.renderTarget = g_renderTarget;
    s.depthStencil = g_depthStencil;
    s.viewport = g_viewport;
    s.pipelineState = g_pipelineState;
    s.depthBias = g_depthBias;
    s.slopeScaledDepthBias = g_slopeScaledDepthBias;
    memcpy(s.vertexShaderConstants, g_vertexShaderConstants, sizeof(g_vertexShaderConstants));
    memcpy(s.pixelShaderConstants, g_pixelShaderConstants, sizeof(g_pixelShaderConstants));
    s.sharedConstants = g_sharedConstants;
    std::copy(std::begin(g_textures), std::end(g_textures), s.textures);
    std::copy(std::begin(g_samplerDescs), std::end(g_samplerDescs), s.samplerDescs);
    s.scissorTestEnable = g_scissorTestEnable;
    s.scissorRect = g_scissorRect;
    std::copy(std::begin(g_vertexBufferViews), std::end(g_vertexBufferViews), s.vertexBufferViews);
    std::copy(std::begin(g_inputSlots), std::end(g_inputSlots), s.inputSlots);
    s.indexBufferView = g_indexBufferView;
    SnapshotSurfaceVariantClears(s.variantClears);
}

// Puts the frame's starting state back, and the command list's bindings the
// frame began with (BeginCommandList), for the right eye's replay.
static void RestoreVRFrameStart()
{
    const auto& s = g_vrFrameStart;
    g_renderTarget = s.renderTarget;
    g_depthStencil = s.depthStencil;
    g_framebuffer = nullptr;
    g_viewport = s.viewport;
    g_pipelineState = s.pipelineState;
    g_depthBias = s.depthBias;
    g_slopeScaledDepthBias = s.slopeScaledDepthBias;
    memcpy(g_vertexShaderConstants, s.vertexShaderConstants, sizeof(g_vertexShaderConstants));
    memcpy(g_pixelShaderConstants, s.pixelShaderConstants, sizeof(g_pixelShaderConstants));
    g_sharedConstants = s.sharedConstants;
    std::copy(std::begin(s.textures), std::end(s.textures), g_textures);
    std::copy(std::begin(s.samplerDescs), std::end(s.samplerDescs), g_samplerDescs);
    g_scissorTestEnable = s.scissorTestEnable;
    g_scissorRect = s.scissorRect;
    std::copy(std::begin(s.vertexBufferViews), std::end(s.vertexBufferViews), g_vertexBufferViews);
    std::copy(std::begin(s.inputSlots), std::end(s.inputSlots), g_inputSlots);
    g_indexBufferView = s.indexBufferView;
    RestoreSurfaceVariantClears(s.variantClears);

    g_dirtyStates = DirtyStates(true);
    g_vrDraw = {};
    g_vrPatchedConstantsBound = false;
    g_vrPatchClipPlane = false;
    g_vrPatchedClipPlaneBound = false;

    auto& commandList = g_commandLists[g_frame];
    commandList->setGraphicsPipelineLayout(g_pipelineLayout.get());
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 0);
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 1);
    commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 2);
    commandList->setGraphicsDescriptorSet(g_samplerDescriptorSet.get(), 3);
    commandList->setGraphicsDescriptorSet(g_conditionalSurveyDescriptorSet.get(), 4);
}

// Runs the recorded commands again (defined after every ProcRenderCommand).
static void ReplayVRCommands();

// Draws the recorded frame again from the state it began in: the right eye.
static void ReplayVRFrame()
{
    auto start = std::chrono::steady_clock::now();

    RestoreVRFrameStart();
    VRBeginReplay();
    ReplayVRCommands();
    VREndReplay();

    g_renderReplayMs += GetMillisecondsSince(start, std::chrono::steady_clock::now());
}

// VR: the end of a frame. A frame that drew the world through the headset's
// views (the left eye, as the game's commands ran; video_vr.cpp) is drawn
// again from its recording for the right eye and shown with head tracking.
// In single-pass stereo, it drew both eyes at once, each into its layer of the
// back buffer. Other frames (menus, movies, loading, split screen) go to the
// floating screen.
static void ExecuteVROutput()
{
    VRViews views;
    bool immersive = (g_vrRecording || g_vrSinglePass) && g_vrImages.eyes[0] != nullptr && g_vrImages.eyes[1] != nullptr && VRIsStereoFrame(views);

    g_vrRecording = false;

    g_vrFrameResult.hud = false;
    g_vrFrameResult.screenAspectRatio = float(Video::s_viewportWidth) / float(std::max(1u, Video::s_viewportHeight));

    if (immersive)
    {
        // The window shows the left eye, with the HUD panel as it sees it.
        OutputVRImage(g_vrImages.eyes[0]);
        MirrorVROutput(&views.eyes[0]);

        if (g_vrSinglePass)
        {
            OutputVRImage(g_vrImages.eyes[1], false, 1);
            VRNoteImmersiveFrame();
        }
        else
        {
            ReplayVRFrame();
            OutputVRImage(g_vrImages.eyes[1]);
        }

        // The HUD panel goes to the screen's image, which immersive frames
        // leave free, and is shown over the eyes.
        if (g_vrHudUsed && g_vrImages.screen != nullptr && g_vrHudOutputPipeline != nullptr)
        {
            OutputVRImage(g_vrImages.screen, true);
            g_vrFrameResult.hud = true;
        }

        g_vrFrameResult.mode = VRFrameMode::Immersive;
        g_vrFrameResult.views = views;
    }
    else
    {
        // The HUD was drawn apart, for a panel, but the frame goes on the
        // floating screen after all.
        CompositeVRHud();

        OutputVRImage(g_vrImages.screen);
        MirrorVROutput();

        g_vrFrameResult.mode = g_vrImages.screen != nullptr ? VRFrameMode::Flat : VRFrameMode::None;
        g_vrFrameResult.views = {};
    }
}

static void ProcRenderCommand(const RenderCommands::ExecuteCommandList& cmd)
{
    if (VR::IsActive() && g_vrOutputTexture != nullptr && g_backBuffer->texture == g_intermediaryBackBufferTexture.get())
    {
        ExecuteVROutput();
    }
    else if (g_swapChainValid)
    {
        auto swapChainTexture = g_swapChain->getTexture(g_backBufferIndex);
        if (g_backBuffer->texture == g_intermediaryBackBufferTexture.get())
        {
            // [VR] VRDebugReplay: the desktop test of the right eye's replay,
            // and of the HUD drawn apart for the panel.
            if (g_vrRecording)
                ReplayVRFrame();

            CompositeVRHud();

            struct
            {
                float gamma;
                uint32_t textureDescriptorIndex;

                int32_t viewportOffsetX;
                int32_t viewportOffsetY;
                int32_t viewportWidth;
                int32_t viewportHeight;

                uint32_t layer;
            } constants;

            constants.gamma = ComputeGammaCorrection();
            constants.textureDescriptorIndex = g_intermediaryBackBufferTextureDescriptorIndex;

            // Single-pass stereo's desktop test ([VR] VRDebugSinglePass): the
            // right eye's layer, which must look the same as the left's.
            constants.layer = g_backBuffer->layerCount - 1;

            constants.viewportOffsetX = (static_cast<int32_t>(g_swapChain->getWidth()) - static_cast<int32_t>(Video::s_viewportWidth)) / 2;
            constants.viewportOffsetY = (static_cast<int32_t>(g_swapChain->getHeight()) - static_cast<int32_t>(Video::s_viewportHeight)) / 2;
            constants.viewportWidth = Video::s_viewportWidth;
            constants.viewportHeight = Video::s_viewportHeight;

            auto &framebuffer = g_backBuffer->framebuffers[swapChainTexture];
            if (!framebuffer)
            {
                RenderFramebufferDesc desc;
                desc.colorAttachments = const_cast<const RenderTexture **>(&swapChainTexture);
                desc.colorAttachmentsCount = 1;
                framebuffer = g_device->createFramebuffer(desc);
            }

            RenderTextureBarrier srcBarriers[] =
            {
                RenderTextureBarrier(g_intermediaryBackBufferTexture.get(), RenderTextureLayout::SHADER_READ),
                RenderTextureBarrier(swapChainTexture, RenderTextureLayout::COLOR_WRITE)
            };

            auto &commandList = g_commandLists[g_frame];
            commandList->barriers(RenderBarrierStage::GRAPHICS, srcBarriers, std::size(srcBarriers));
            commandList->setGraphicsPipelineLayout(g_pipelineLayout.get());
            commandList->setPipeline(g_gammaCorrectionPipeline.get());
            commandList->setGraphicsDescriptorSet(g_textureDescriptorSet.get(), 0);
            SetRootDescriptor(g_uploadAllocators[g_frame].allocate<false>(&constants, sizeof(constants), 0x100), 2);
            commandList->setFramebuffer(framebuffer.get());
            SetHostViewport(commandList.get(), RenderViewport(0.0f, 0.0f, g_swapChain->getWidth(), g_swapChain->getHeight()));
            SetHostScissor(commandList.get(), RenderRect(0, 0, g_swapChain->getWidth(), g_swapChain->getHeight()));
            commandList->drawInstanced(3, 1, 0, 0);
            commandList->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(swapChainTexture, RenderTextureLayout::PRESENT));
        }
        else
        {
            AddBarrier(g_backBuffer, RenderTextureLayout::PRESENT);
            FlushBarriers();
        }
    }

    g_vrRecording = false;
    g_vrRecordedCommands.clear();
    VREndRenderFrame();

    auto &commandList = g_commandLists[g_frame];
    commandList->writeTimestamp(g_queryPools[g_frame].get(), 1);
    commandList->end();

    if (g_swapChainValid)
    {
        const RenderCommandList *commandLists[] = { commandList.get() };
        RenderCommandSemaphore *waitSemaphores[] = { g_acquireSemaphores[g_frame].get() };
        RenderCommandSemaphore *signalSemaphores[] = { g_renderSemaphores[g_backBufferIndex].get() };

        g_queue->executeCommandLists(
            commandLists, std::size(commandLists),
            waitSemaphores, std::size(waitSemaphores),
            signalSemaphores, std::size(signalSemaphores),
            g_commandFences[g_frame].get());
    }
    else
    {
        g_queue->executeCommandLists(commandList.get(), g_commandFences[g_frame].get());
    }

    g_commandListStates[g_frame] = true;

    // VR timings: the render thread's for this frame (its busy time from here
    // on counts towards the next).
    {
        auto now = std::chrono::steady_clock::now();
        g_renderFrameTimings.renderSpan = g_renderFrameStart != std::chrono::steady_clock::time_point{} ? GetMillisecondsSince(g_renderFrameStart, now) : 0.0;
        g_renderFrameTimings.renderBusy = g_renderBusyMs + GetMillisecondsSince(g_renderBatchStart, now);
        g_renderFrameTimings.replay = g_renderReplayMs;
        g_renderFrameTimings.constantUploads = g_renderConstantUploadMs;
        g_renderFrameTimings.constantKB = g_renderConstantUploadKB;
        g_renderBusyMs = 0.0;
        g_renderBatchStart = now;
    }

    g_executedCommandList = true;
    g_executedCommandList.notify_one();
}

static void ProcRenderCommand(const RenderCommands::BeginCommandList& cmd)
{
    g_renderFrameStart = std::chrono::steady_clock::now();
    g_renderReplayMs = 0.0;
    g_renderConstantUploadMs = 0.0;
    g_renderConstantUploadKB = 0.0;
    g_renderFrame = g_frame;
    DestructTempResources();
    BeginCommandList();

    // VR: the frame is recorded, to be drawn again for the right eye (and
    // flat, for [VR] VRDebugReplay's desktop test); in single-pass stereo it
    // draws both eyes at once instead.
    bool stereo = VR::IsActive() && g_vrOutputTexture != nullptr && g_backBuffer->texture == g_intermediaryBackBufferTexture.get();
    g_vrRecording = !g_vrSinglePass &&
        (stereo || (Config::VRDebugReplay && !VR::IsActive() && g_backBuffer->texture == g_intermediaryBackBufferTexture.get()));
    g_vrRecordedCommands.clear();

    if (g_vrRecording)
        SnapshotVRFrameStart();

    // The HUD may be drawn apart for the panel when the frame is drawn per
    // eye, which then leaves it out.
    g_vrHudUsed = false;
    g_vrConstantBlockPerEye = false;
    VRBeginRenderFrame(stereo, (g_vrRecording || g_vrSinglePass) && g_vrHudSurface != nullptr, g_vrSinglePass);
}

static GuestSurface* GetBackBuffer()
{
    if (g_backBuffer)
        g_backBuffer->AddRef();

    return g_backBuffer;
}

static GuestSurface* GetDepthStencil()
{
    if (g_depthStencil)
        g_depthStencil->AddRef();

    return g_depthStencil;
}

RenderSampleCounts GetRenderSampleCount()
{
    switch (Config::AntiAliasing)
    {
        case EAntiAliasing::MSAA2x:
            return RenderSampleCount::COUNT_2;
        case EAntiAliasing::MSAA4x:
            return RenderSampleCount::COUNT_4;
        case EAntiAliasing::MSAA8x:
            return RenderSampleCount::COUNT_8;
        default:
            return RenderSampleCount::COUNT_1;
    }
}

void Video::ComputeViewportDimensions()
{
    if (VR::IsActive())
    {
        // The game draws for a 16:9 screen with as many pixels as an eye's image:
        // its 2D (HUD, menus, movies) is laid out as on that screen, and the
        // floating screen takes its shape. The headset's images are stretched
        // from it. The window only mirrors the headset.
        constexpr double aspectRatio = 16.0 / 9.0;
        double pixels = double(VR::GetRenderWidth()) * double(VR::GetRenderHeight());

        s_viewportHeight = std::max(2u, uint32_t(round(sqrt(pixels / aspectRatio))) & ~1u);
        s_viewportWidth = std::max(2u, uint32_t(round(s_viewportHeight * aspectRatio)) & ~1u);
        AspectRatioPatches::ComputeOffsets();
        return;
    }

    uint32_t width = g_swapChain->getWidth();
    uint32_t height = g_swapChain->getHeight();
    float aspectRatio = static_cast<float>(width) / static_cast<float>(height);

    switch (Config::AspectRatio)
    {
        case EAspectRatio::Original:
        {
            if (aspectRatio > WIDE_ASPECT_RATIO)
            {
                s_viewportWidth = height * 16 / 9;
                s_viewportHeight = height;
            }
            else
            {
                s_viewportWidth = width;
                s_viewportHeight = width * 9 / 16;
            }

            break;
        }

        default:
            s_viewportWidth = width;
            s_viewportHeight = height;
            break;
    }

    AspectRatioPatches::ComputeOffsets();
}

void DiscardTexture(GuestBaseTexture* texture, RenderTextureLayout layout)
{
    if (g_backend == Backend::D3D12)
    {
        std::lock_guard lock(g_discardMutex);

        g_discardCommandList->begin();
        auto& layoutRef = GetLayoutRef(texture);
        if (layoutRef != layout)
        {
            g_discardCommandList->barriers(RenderBarrierStage::GRAPHICS, RenderTextureBarrier(texture->texture, layout));
            layoutRef = layout;
        }

        g_discardCommandList->discardTexture(texture->texture);
        g_discardCommandList->end();

        g_queue->executeCommandLists(g_discardCommandList.get(), g_discardCommandFence.get());
        g_queue->waitForCommandFence(g_discardCommandFence.get());
    }
}

static void FlushViewport()
{
    auto& commandList = g_commandLists[g_frame];

    if (g_dirtyStates.viewport)
    {
        auto viewport = g_viewport;

        if (viewport.minDepth > viewport.maxDepth)
            std::swap(viewport.minDepth, viewport.maxDepth);

        SetHostViewport(commandList.get(), viewport);

        g_dirtyStates.viewport = false;
    }

    if (g_dirtyStates.scissorRect)
    {
        auto scissorRect = g_scissorTestEnable ? g_scissorRect : RenderRect(
            g_viewport.x,
            g_viewport.y,
            g_viewport.x + g_viewport.width,
            g_viewport.y + g_viewport.height);

        SetHostScissor(commandList.get(), scissorRect);

        g_dirtyStates.scissorRect = false;
    }
}

static void SetTextureInRenderThread(uint32_t index, GuestTexture* texture)
{
    AddBarrier(texture, RenderTextureLayout::SHADER_READ);

    auto viewDimension = texture != nullptr ? texture->viewDimension : RenderTextureViewDimension::UNKNOWN;

    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.texture2DIndices[index],
        viewDimension == RenderTextureViewDimension::TEXTURE_2D ? texture->descriptorIndex : TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D);

    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.texture2DArrayIndices[index], texture != nullptr &&
        viewDimension == RenderTextureViewDimension::TEXTURE_2D ? texture->descriptorIndex : TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D_ARRAY);

    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.textureCubeIndices[index], texture != nullptr &&
        viewDimension == RenderTextureViewDimension::TEXTURE_CUBE ? texture->descriptorIndex : TEXTURE_DESCRIPTOR_NULL_TEXTURE_CUBE);
}

static void SetSurface(uint32_t index, GuestSurface* surface)
{
    AddBarrier(surface, RenderTextureLayout::SHADER_READ);

    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.texture2DIndices[index], surface->descriptorIndex);
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.texture2DArrayIndices[index], static_cast<uint32_t>(TEXTURE_DESCRIPTOR_NULL_TEXTURE_2D_ARRAY));
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.textureCubeIndices[index], static_cast<uint32_t>(TEXTURE_DESCRIPTOR_NULL_TEXTURE_CUBE));
}

static void ProcRenderCommand(const RenderCommands::StretchRect& args)
{
    const bool isDepthStencil = (args.flags & 0x4) != 0;
    const auto surface = isDepthStencil ? g_depthStencil : g_renderTarget;

    VROnTextureCopy(args.texture, surface);

    // Already rendered into the destination slice, so only the texture slots need rebinding.
    if (surface->sliceTexture == args.texture && surface->slice == args.destSliceOrFace)
    {
        for (uint32_t i = 0; i < std::size(g_textures); i++)
        {
            if (g_textures[i] == args.texture)
                SetTextureInRenderThread(i, args.texture);
        }

        return;
    }

    if (surface->sliceTexture != nullptr)
    {
        surface->sliceTexture->sliceSurfaces.erase(surface);
        ClearSliceRedirect(surface);
    }

    // Erase previous pending command so it doesn't cause the texture to be overridden.
    if (args.texture->sourceSurface != nullptr)
        args.texture->sourceSurface->destinationTextures.erase(args.texture);

    args.texture->sourceSurface = surface;

    surface->destinationTextures.emplace(args.texture, args.destSliceOrFace);

    // If the texture is assigned to any slots, set it again. This'll also push the barrier.
    for (uint32_t i = 0; i < std::size(g_textures); i++)
    {
        if (g_textures[i] == args.texture)
        {
            // Set the original texture for MSAA and surface-to-array textures as they always get resolved.
            if (surface->sampleCount != RenderSampleCount::COUNT_1 ||
                args.texture->type == ResourceType::ArrayTexture)
            {
                SetTextureInRenderThread(i, args.texture);
                g_pendingResolves.emplace(surface);
            }
            else
            {
                SetSurface(i, surface);
            }
        }
    }

    // Remember to clear later.
    g_pendingSurfaceCopies.emplace(surface);
}

static void ProcRenderCommand(const RenderCommands::SetRenderTarget& args)
{
    SetDirtyValue(g_dirtyStates.renderTargetAndDepthStencil, g_renderTarget, args.renderTarget);
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.renderTargetFormat, args.renderTarget != nullptr ? args.renderTarget->format : RenderFormat::UNKNOWN);
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.sampleCount, args.renderTarget != nullptr ? args.renderTarget->sampleCount : RenderSampleCount::COUNT_1);

    // When alpha to coverage is enabled, update the alpha test mode as it's dependent on sample count.
    SetAlphaTestMode((g_pipelineState.specConstants & (SPEC_CONSTANT_ALPHA_TEST | SPEC_CONSTANT_ALPHA_TO_COVERAGE)) != 0);
}

static void ProcRenderCommand(const RenderCommands::SetDepthStencilSurface& args)
{
    SetDirtyValue(g_dirtyStates.renderTargetAndDepthStencil, g_depthStencil, args.depthStencil);
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.depthStencilFormat, args.depthStencil != nullptr ? args.depthStencil->format : RenderFormat::UNKNOWN);
}

static bool UseShaderResolve(GuestSurface* surface)
{
    // We place all barriers beforehand, so we need to determine if *any* of the resolve
    // operations need to be done with a shader.
    for (const auto [texture, slice] : surface->destinationTextures)
    {
        // Do shader resolve if the surface is not multisampled, the format does not match,
        // or the surface is depth and resolve modes are not supported.
        if (surface->sampleCount == RenderSampleCount::COUNT_1 ||
            surface->format != texture->format ||
            (RenderFormatIsDepth(surface->format) && (!g_capabilities.resolveModes || !g_hardwareDepthResolve)))
            return true;

        // Single-pass stereo: a resolve fills the layers both have; a texture
        // with more layers than the surface gets its one in each.
        if (texture->type != ResourceType::ArrayTexture && texture->layerCount > GetVRSurfaceLayerCount(surface))
            return true;
    }

    return false;
}

static bool PopulateBarriersForStretchRect(GuestSurface* renderTarget, GuestSurface* depthStencil)
{
    bool addedAny = false;

    for (const auto surface : { renderTarget, depthStencil })
    {
        if (surface != nullptr && !surface->destinationTextures.empty())
        {
            RenderTextureLayout srcLayout = RenderTextureLayout::RESOLVE_SOURCE;
            RenderTextureLayout dstLayout = RenderTextureLayout::RESOLVE_DEST;

            if (UseShaderResolve(surface))
            {
                srcLayout = RenderTextureLayout::SHADER_READ;
                dstLayout = RenderFormatIsDepth(surface->format) ? RenderTextureLayout::DEPTH_WRITE : RenderTextureLayout::COLOR_WRITE;
            }

            AddBarrier(surface, srcLayout);

            for (const auto texture : surface->destinationTextures | std::views::keys)
                AddBarrier(texture, dstLayout);

            addedAny = true;
        }
    }

    return addedAny;
}

static void ExecutePendingStretchRectCommands(GuestSurface* renderTarget, GuestSurface* depthStencil)
{
    auto& commandList = g_commandLists[g_frame];

    for (const auto surface : { renderTarget, depthStencil })
    {
        if (surface != nullptr && !surface->destinationTextures.empty())
        {
            const bool multiSampling = surface->sampleCount != RenderSampleCount::COUNT_1;
            const bool isDepthStencil = RenderFormatIsDepth(surface->format);
            const bool shaderResolve = UseShaderResolve(surface);

            for (const auto [texture, slice] : surface->destinationTextures)
            {
                if (shaderResolve)
                {
                    RenderPipeline* pipeline = nullptr;

                    if (multiSampling)
                    {
                        uint32_t pipelineIndex = 0;

                        switch (surface->sampleCount)
                        {
                        case RenderSampleCount::COUNT_2:
                            pipelineIndex = 0;
                            break;
                        case RenderSampleCount::COUNT_4:
                            pipelineIndex = 1;
                            break;
                        case RenderSampleCount::COUNT_8:
                            pipelineIndex = 2;
                            break;
                        default:
                            assert(false && "Unsupported MSAA sample count");
                            break;
                        }

                        if (isDepthStencil)
                        {
                            pipeline = g_resolveMsaaDepthPipelines[pipelineIndex].get();
                        }
                        else
                        {
                            auto& resolveMsaaColorPipeline = g_resolveMsaaColorPipelines[surface->format][pipelineIndex];
                            if (resolveMsaaColorPipeline == nullptr)
                            {
                                RenderGraphicsPipelineDesc desc;
                                desc.pipelineLayout = g_pipelineLayout.get();
                                desc.vertexShader = g_copyShader.get();
                                desc.pixelShader = g_resolveMsaaColorShaders[pipelineIndex].get();
                                desc.renderTargetFormat[0] = texture->format;
                                desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
                                desc.renderTargetCount = 1;
                                resolveMsaaColorPipeline = CreateHostPipeline(desc);
                            }

                            pipeline = resolveMsaaColorPipeline.get();
                        }
                    }
                    else
                    {
                        if (isDepthStencil)
                        {
                            pipeline = g_copyDepthPipeline.get();
                        }
                        else
                        {
                            auto& copyColorPipeline = g_copyColorPipelines[texture->format];
                            if (copyColorPipeline == nullptr)
                            {
                                RenderGraphicsPipelineDesc desc;
                                desc.pipelineLayout = g_pipelineLayout.get();
                                desc.vertexShader = g_copyShader.get();
                                desc.pixelShader = g_copyColorShader.get();
                                desc.renderTargetFormat[0] = texture->format;
                                desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
                                desc.renderTargetCount = 1;
                                copyColorPipeline = CreateHostPipeline(desc);
                            }

                            pipeline = copyColorPipeline.get();
                        }
                    }

                    const auto framebuffer = GetTextureFramebuffer(texture, slice);

                    if (g_framebuffer != framebuffer)
                    {
                        commandList->setFramebuffer(framebuffer);
                        g_framebuffer = framebuffer;
                    }

                    commandList->setPipeline(pipeline);
                    SetHostViewport(commandList.get(), RenderViewport(0.0f, 0.0f, static_cast<float>(texture->width), static_cast<float>(texture->height), 0.0f, 1.0f));
                    SetHostScissor(commandList.get(), RenderRect(0, 0, texture->width, texture->height));
                    commandList->setGraphicsPushConstants(0, &surface->descriptorIndex, 0, sizeof(uint32_t));

                    // Single-pass stereo: into each layer of the texture (an
                    // array texture's slice has one), from the surface's same
                    // layer or its last.
                    commandList->drawInstanced(3, GetVRHostInstanceCount(texture->type == ResourceType::ArrayTexture ? 1 : texture->layerCount), 0, 0);

                    g_dirtyStates.renderTargetAndDepthStencil = true;
                    g_dirtyStates.viewport = true;
                    g_dirtyStates.pipelineState = true;
                    g_dirtyStates.scissorRect = true;

                    if (g_backend != Backend::D3D12)
                    {
                        g_dirtyStates.vertexShaderConstants = true; // The push constant call invalidates vertex shader constants.
                        g_dirtyStates.depthBias = true; // Static depth bias in copy pipeline invalidates dynamic depth bias.
                    }
                }
                else if (isDepthStencil)
                    commandList->resolveTextureRegion(texture->texture, 0, 0, surface->texture, nullptr, RenderResolveMode::MIN);
                else
                    commandList->resolveTexture(texture->texture, surface->texture);

                texture->sourceSurface = nullptr;

                // Check if any texture slots had this texture assigned, and make it point back at the original texture.
                for (uint32_t i = 0; i < std::size(g_textures); i++)
                {
                    if (g_textures[i] == texture)
                        SetTextureInRenderThread(i, texture);
                }
            }

            // The slice now holds the surface's contents, so keep rendering there and skip future copies.
            if (surface->destinationTextures.size() == 1)
            {
                const auto [texture, slice] = *surface->destinationTextures.begin();

                if (CanRenderToSlice(surface, texture))
                    SetSliceRedirect(surface, texture, slice);
            }

            surface->destinationTextures.clear();
        }
    }
}

static void ProcRenderCommand(const RenderCommands::ExecutePendingStretchRectCommands& args)
{
    bool foundAny = false;

    for (const auto surface : g_pendingSurfaceCopies)
    {
        // Depth stencil textures in this game are guaranteed to be transient.
        if (!RenderFormatIsDepth(surface->format))
            foundAny |= PopulateBarriersForStretchRect(surface, nullptr);
    }

    if (foundAny)
    {
        FlushBarriers();

        for (const auto surface : g_pendingSurfaceCopies)
        {
            if (!RenderFormatIsDepth(surface->format))
                ExecutePendingStretchRectCommands(surface, nullptr);

            for (const auto texture : surface->destinationTextures | std::views::keys)
                texture->sourceSurface = nullptr;

            surface->destinationTextures.clear();
        }
    }

    g_pendingSurfaceCopies.clear();
    g_pendingResolves.clear();
}

static bool SharesStorage(const GuestSurface* lhs, const GuestSurface* rhs)
{
    return lhs != nullptr && rhs != nullptr && lhs->texture == rhs->texture;
}

static void FlushPendingCopiesForAliasedStorage(const GuestSurface* renderTarget, const GuestSurface* depthStencil)
{
    bool foundAny = false;

    for (const auto surface : g_pendingSurfaceCopies)
    {
        if (SharesStorage(surface, renderTarget) || SharesStorage(surface, depthStencil))
        {
            const bool isDepthStencil = RenderFormatIsDepth(surface->format);
            foundAny |= PopulateBarriersForStretchRect(isDepthStencil ? nullptr : surface, isDepthStencil ? surface : nullptr);
        }
    }

    if (foundAny)
    {
        FlushBarriers();

        for (const auto surface : g_pendingSurfaceCopies)
        {
            if (SharesStorage(surface, renderTarget) || SharesStorage(surface, depthStencil))
            {
                const bool isDepthStencil = RenderFormatIsDepth(surface->format);
                ExecutePendingStretchRectCommands(isDepthStencil ? nullptr : surface, isDepthStencil ? surface : nullptr);
            }
        }
    }
}

static void ProcRenderCommand(const RenderCommands::Clear& args)
{
    FlushPendingCopiesForAliasedStorage(g_renderTarget, g_depthStencil);

    AddBarrier(g_renderTarget, RenderTextureLayout::COLOR_WRITE);
    AddBarrier(g_depthStencil, RenderTextureLayout::DEPTH_WRITE);
    FlushBarriers();

    bool canClearInOnePass = (g_renderTarget == nullptr) || (g_depthStencil == nullptr) ||
        (g_renderTarget->width == g_depthStencil->width && g_renderTarget->height == g_depthStencil->height);

    if (canClearInOnePass)
    {
        SetFramebuffer(g_renderTarget, g_depthStencil, true);
    }

    auto& commandList = g_commandLists[g_frame];

    bool clearColor = (args.flags & D3DCLEAR_TARGET) != 0;
    bool clearDepth = (args.flags & D3DCLEAR_ZBUFFER) != 0;
    bool clearStencil = (args.flags & D3DCLEAR_STENCIL) != 0;

    // Try to propogate clears to aliased texture variants.
    // Note, this contains a bit of a hack to avoid the main depth buf
    // getting cleared to a value that makes every pixel fail depth test.
    if (g_renderTarget != nullptr && g_renderTarget->variant != nullptr &&
        (g_renderTarget->variant->deferredClearFlags & D3DCLEAR_TARGET) != 0)
    {
        clearColor = true;
        g_renderTarget->variant->deferredClearFlags &= ~D3DCLEAR_TARGET;
    }

    if (g_depthStencil != nullptr && g_depthStencil->variant != nullptr &&
        (g_depthStencil->variant->deferredClearFlags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) != 0)
    {
        clearDepth |= (g_depthStencil->variant->deferredClearFlags & D3DCLEAR_ZBUFFER) != 0;
        clearStencil |= (g_depthStencil->variant->deferredClearFlags & D3DCLEAR_STENCIL) != 0;
        g_depthStencil->variant->deferredClearFlags &= ~(D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL);
    }

    if (g_renderTarget != nullptr && clearColor)
    {
        if (!canClearInOnePass) {
            SetFramebuffer(g_renderTarget, nullptr, true);
        }

        commandList->clearColor(0, RenderColor(args.color[0], args.color[1], args.color[2], args.color[3]));
    }

    if (g_depthStencil != nullptr && (clearDepth || clearStencil))
    {
        if (!canClearInOnePass) {
            SetFramebuffer(nullptr, g_depthStencil, true);
        }

        commandList->clearDepthStencil(clearDepth, clearStencil, args.z, args.stencil);
    }

    PropagateDeferredClear(g_renderTarget, g_depthStencil, args);
}

static void ApplyDeferredVariantClears(const GuestSurface* renderTarget, const GuestSurface* depthStencil)
{
    auto& commandList = g_commandLists[g_frame];

    if (renderTarget != nullptr && renderTarget->variant != nullptr &&
        (renderTarget->variant->deferredClearFlags & D3DCLEAR_TARGET) != 0)
    {
        auto variant = renderTarget->variant;

        commandList->clearColor(0, RenderColor(variant->deferredClearColor[0], variant->deferredClearColor[1],
            variant->deferredClearColor[2], variant->deferredClearColor[3]));

        variant->deferredClearFlags &= ~D3DCLEAR_TARGET;
    }

    if (depthStencil != nullptr && depthStencil->variant != nullptr &&
        (depthStencil->variant->deferredClearFlags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) != 0)
    {
        auto variant = depthStencil->variant;
        const bool clearDepth = (variant->deferredClearFlags & D3DCLEAR_ZBUFFER) != 0;
        const bool clearStencil = (variant->deferredClearFlags & D3DCLEAR_STENCIL) != 0;

        commandList->clearDepthStencil(clearDepth, clearStencil, variant->deferredClearZ, variant->deferredClearStencil);

        variant->deferredClearFlags &= ~(D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL);
    }
}

static void ProcRenderCommand(const RenderCommands::SetViewport& args)
{
    SetDirtyValue<float>(g_dirtyStates.viewport, g_viewport.x, args.x);
    SetDirtyValue<float>(g_dirtyStates.viewport, g_viewport.y, args.y);
    SetDirtyValue<float>(g_dirtyStates.viewport, g_viewport.width, args.width);
    SetDirtyValue<float>(g_dirtyStates.viewport, g_viewport.height, args.height);
    SetDirtyValue<float>(g_dirtyStates.viewport, g_viewport.minDepth, args.minDepth);
    SetDirtyValue<float>(g_dirtyStates.viewport, g_viewport.maxDepth, args.maxDepth);

    uint32_t specConstants = g_pipelineState.specConstants;
    if (args.minDepth > args.maxDepth)
        specConstants |= SPEC_CONSTANT_REVERSE_Z;
    else
        specConstants &= ~SPEC_CONSTANT_REVERSE_Z;

    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.specConstants, specConstants);

    g_dirtyStates.scissorRect |= g_dirtyStates.viewport;
}

static void ProcRenderCommand(const RenderCommands::SetTexture& args)
{
    // If a pending copy operation is detected, set the source surface. The indices will be fixed later if flushing is necessary.
    bool shouldSetTexture = true;
    if (args.texture != nullptr && args.texture->sourceSurface != nullptr)
    {
        // MSAA surfaces or surface-to-array need to be resolved and cannot be used directly.
        if (args.texture->sourceSurface->sampleCount != RenderSampleCount::COUNT_1 ||
            args.texture->type == ResourceType::ArrayTexture)
        {
            g_pendingResolves.emplace(args.texture->sourceSurface);
        }
        else
        {
            SetSurface(args.index, args.texture->sourceSurface);
            shouldSetTexture = false;
        }
    }

    if (shouldSetTexture)
        SetTextureInRenderThread(args.index, args.texture);

    g_textures[args.index] = args.texture;
}

static void ProcRenderCommand(const RenderCommands::SetScissorRect& args)
{
    SetDirtyValue<int32_t>(g_dirtyStates.scissorRect, g_scissorRect.top, args.top);
    SetDirtyValue<int32_t>(g_dirtyStates.scissorRect, g_scissorRect.left, args.left);
    SetDirtyValue<int32_t>(g_dirtyStates.scissorRect, g_scissorRect.bottom, args.bottom);
    SetDirtyValue<int32_t>(g_dirtyStates.scissorRect, g_scissorRect.right, args.right);
}

static RenderPipeline* CreateGraphicsPipelineInRenderThread(PipelineState pipelineState)
{
    SanitizePipelineState(pipelineState);

    XXH64_hash_t hash = GetPipelineStateHash(pipelineState);
    auto& pipeline = g_pipelines[hash];
    if (pipeline == nullptr)
    {
        pipeline = CreateGraphicsPipeline(pipelineState);

#ifdef ASYNC_PSO_DEBUG
        if (App::s_isLoading)
            ++g_pipelinesCreatedAsynchronously;
        else
            ++g_pipelinesCreatedInRenderThread;

        pipeline->setName(fmt::format("{} {} {} {:X}", App::s_isLoading ? "ASYNC" : "",
            pipelineState.vertexShader->name, pipelineState.pixelShader != nullptr ? pipelineState.pixelShader->name : "<none>", hash));

        if (!App::s_isLoading)
        {
            std::lock_guard lock(g_debugMutex);
            g_pipelineDebugText = fmt::format(
                "{:X}\n"
                "    vertexShader: {}\n"
                "    pixelShader: {}\n"
                "    vertexDeclaration: {:X}\n"
                "    zEnable: {}\n"
                "    zWriteEnable: {}\n"
                "    stencilEnable: {}\n"
                "    stencilTwoSided: {}\n"
                "    srcBlend: {}\n"
                "    destBlend: {}\n"
                "    cullMode: {}\n"
                "    frontFace: {}\n"
                "    zFunc: {}\n"
                "    stencilFunc: {}\n"
                "    stencilFail: {}\n"
                "    stencilZFail: {}\n"
                "    stencilPass: {}\n"
                "    stencilFuncCCW: {}\n"
                "    stencilFailCCW: {}\n"
                "    stencilZFailCCW: {}\n"
                "    stencilPassCCW: {}\n"
                "    stencilMask: {}\n"
                "    stencilWriteMask: {}\n"
                "    stencilRef: {}\n"
                "    alphaBlendEnable: {}\n"
                "    blendOp: {}\n"
                "    slopeScaledDepthBias: {}\n"
                "    depthBias: {}\n"
                "    srcBlendAlpha: {}\n"
                "    destBlendAlpha: {}\n"
                "    blendOpAlpha: {}\n"
                "    colorWriteEnable: {:X}\n"
                "    primitiveTopology: {}\n"
                "    vertexStrides[0]: {}\n"
                "    vertexStrides[1]: {}\n"
                "    vertexStrides[2]: {}\n"
                "    vertexStrides[3]: {}\n"
                "    renderTargetFormat: {}\n"
                "    depthStencilFormat: {}\n"
                "    sampleCount: {}\n"
                "    enableAlphaToCoverage: {}\n"
                "    enableConditionalSurvey: {}\n"
                "    specConstants: {:X}\n\n",
                hash,
                pipelineState.vertexShader->name,
                pipelineState.pixelShader != nullptr ? pipelineState.pixelShader->name : "<none>",
                reinterpret_cast<size_t>(pipelineState.vertexDeclaration),
                pipelineState.zEnable,
                pipelineState.zWriteEnable,
                pipelineState.stencilEnable,
                pipelineState.stencilTwoSided,
                magic_enum::enum_name(pipelineState.srcBlend),
                magic_enum::enum_name(pipelineState.destBlend),
                magic_enum::enum_name(pipelineState.cullMode),
                magic_enum::enum_name(pipelineState.frontFace),
                magic_enum::enum_name(pipelineState.zFunc),
                magic_enum::enum_name(pipelineState.stencilFunc),
                magic_enum::enum_name(pipelineState.stencilFail),
                magic_enum::enum_name(pipelineState.stencilZFail),
                magic_enum::enum_name(pipelineState.stencilPass),
                magic_enum::enum_name(pipelineState.stencilFuncCCW),
                magic_enum::enum_name(pipelineState.stencilFailCCW),
                magic_enum::enum_name(pipelineState.stencilZFailCCW),
                magic_enum::enum_name(pipelineState.stencilPassCCW),
                pipelineState.stencilMask,
                pipelineState.stencilWriteMask,
                pipelineState.stencilRef,
                pipelineState.alphaBlendEnable,
                magic_enum::enum_name(pipelineState.blendOp),
                pipelineState.slopeScaledDepthBias,
                pipelineState.depthBias,
                magic_enum::enum_name(pipelineState.srcBlendAlpha),
                magic_enum::enum_name(pipelineState.destBlendAlpha),
                magic_enum::enum_name(pipelineState.blendOpAlpha),
                pipelineState.colorWriteEnable,
                magic_enum::enum_name(pipelineState.primitiveTopology),
                pipelineState.vertexStrides[0],
                pipelineState.vertexStrides[1],
                pipelineState.vertexStrides[2],
                pipelineState.vertexStrides[3],
                magic_enum::enum_name(pipelineState.renderTargetFormat),
                magic_enum::enum_name(pipelineState.depthStencilFormat),
                pipelineState.sampleCount,
                pipelineState.enableAlphaToCoverage,
                pipelineState.enableConditionalSurvey,
                pipelineState.specConstants)
                + g_pipelineDebugText;
        }
#endif

#ifdef PSO_CACHING
        std::lock_guard lock(g_pipelineCacheMutex);
        g_pipelineStatesToCache.emplace(hash, pipelineState);
#endif
    }

    return pipeline.get();
}

static void ProcRenderCommand(const RenderCommands::SetBooleans& args)
{
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.booleans, args.booleans);
}

static void ProcRenderCommand(const RenderCommands::SetSamplerState& args)
{
    const auto addressU = ConvertTextureAddressMode((args.data0 >> 10) & 0x7);
    const auto addressV = ConvertTextureAddressMode((args.data0 >> 13) & 0x7);
    const auto addressW = ConvertTextureAddressMode((args.data0 >> 16) & 0x7);
    auto magFilter = ConvertTextureFilter((args.data3 >> 19) & 0x3);
    auto minFilter = ConvertTextureFilter((args.data3 >> 21) & 0x3);
    auto mipFilter = ConvertTextureFilter((args.data3 >> 23) & 0x3);
    const auto borderColor = ConvertBorderColor(args.data5 & 0x3);

    bool anisotropyEnabled = Config::AnisotropicFiltering > 0 && mipFilter == RenderFilter::LINEAR;
    if (anisotropyEnabled)
    {
        magFilter = RenderFilter::LINEAR;
        minFilter = RenderFilter::LINEAR;
    }

    auto& samplerDesc = g_samplerDescs[args.index];

    bool dirty = false;

    SetDirtyValue(dirty, samplerDesc.addressU, addressU);
    SetDirtyValue(dirty, samplerDesc.addressV, addressV);
    SetDirtyValue(dirty, samplerDesc.addressW, addressW);
    SetDirtyValue(dirty, samplerDesc.minFilter, minFilter);
    SetDirtyValue(dirty, samplerDesc.magFilter, magFilter);
    SetDirtyValue(dirty, samplerDesc.mipmapMode, static_cast<RenderMipmapMode>(mipFilter));
    SetDirtyValue(dirty, samplerDesc.maxAnisotropy, anisotropyEnabled ? Config::AnisotropicFiltering : 1u);
    SetDirtyValue(dirty, samplerDesc.anisotropyEnabled, anisotropyEnabled);
    SetDirtyValue(dirty, samplerDesc.borderColor, borderColor);

    if (dirty)
    {
        auto& [descriptorIndex, sampler] = g_samplerStates[XXH3_64bits(&samplerDesc, sizeof(RenderSamplerDesc))];
        if (descriptorIndex == NULL)
        {
            descriptorIndex = g_samplerStates.size();
            sampler = g_device->createSampler(samplerDesc);

            g_samplerDescriptorSet->setSampler(descriptorIndex - 1, sampler.get());
        }

        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.samplerIndices[args.index], descriptorIndex - 1);
    }
}

static void ProcRenderCommand(const RenderCommands::SetVertexShaderConstants& args)
{
    assert((args.index * sizeof(uint32_t) + args.size) <= sizeof(g_vertexShaderConstants));

    memcpy(&g_vertexShaderConstants[args.index], args.memory, args.size);
    g_dirtyStates.vertexShaderConstants = true;
}

static void ProcRenderCommand(const RenderCommands::SetPixelShaderConstants& args)
{
    assert((args.index * sizeof(uint32_t) + args.size) <= sizeof(g_pixelShaderConstants));

    memcpy(&g_pixelShaderConstants[args.index], args.memory, args.size);
    g_dirtyStates.pixelShaderConstants = true;
}

static void ProcRenderCommand(const RenderCommands::AddPipeline& args)
{
    auto& pipeline = g_pipelines[args.hash];

    if (pipeline == nullptr)
    {
        pipeline = std::unique_ptr<RenderPipeline>(args.pipeline);
#ifdef ASYNC_PSO_DEBUG
        ++g_pipelinesCreatedAsynchronously;
#endif
    }
    else
    {
#ifdef ASYNC_PSO_DEBUG
        ++g_pipelinesDropped;
#endif
        delete args.pipeline;
    }
}

// VR: looks at each draw before its state is flushed (video_vr.cpp), and
// returns how it is drawn. up: a DrawPrimitiveUP's vertices.
static VRDrawRoute PrepareVRDraw(const RenderCommands::DrawPrimitiveUP* up = nullptr)
{
    g_vrDraw = {};
    VRDrawRoute route = VRDrawRoute::Draw;

    if (VRIsAnalysingDraws())
    {
        VRDrawState state{};
        state.vertexShader = g_pipelineState.vertexShader;
        state.pixelShader = g_pipelineState.pixelShader;
        state.renderTarget = g_renderTarget;
        state.depthStencil = g_depthStencil;
        state.intoBackBuffer = g_pipelineState.colorWriteEnable != 0 && g_renderTarget != nullptr && g_backBuffer != nullptr &&
            g_renderTarget->texture == g_backBuffer->texture;
        state.vertexShaderConstants = g_vertexShaderConstants;
        state.textures = g_textures;

        if (up != nullptr)
        {
            state.vertices = reinterpret_cast<const uint8_t*>(up->vertexStreamZeroData);
            state.vertexStride = up->vertexStreamZeroStride;
            state.vertexCount = up->primitiveCount;
        }

        g_vrDraw = VROnDraw(state);

        // The HUD panel's routes need its texture; draws skipped in VR are skipped anyway.
        if (g_vrHudSurface != nullptr || g_vrDraw.route == VRDrawRoute::Skip)
            route = g_vrDraw.route;
    }

    bool patch = g_vrDraw.eyes[0].patch || g_vrDraw.eyes[1].patch;
    g_vrPatchClipPlane = patch && g_sharedConstants.clipPlaneEnabled;

    if (patch || g_vrPatchedConstantsBound)
        g_dirtyStates.vertexShaderConstants = true;

    if (g_vrPatchClipPlane || g_vrPatchedClipPlaneBound)
        g_dirtyStates.sharedConstants = true;

    return route;
}

// VR: an eye's transform of a DrawPrimitiveUP's vertices
// (VRDrawDecision::Eye::vertexTransform), on their upload copy (host byte
// order): the first two floats of each.
static void TransformVRVertices(uint8_t* vertices, uint32_t count, uint32_t stride, const float* m)
{
    if (vertices == nullptr || stride < 8)
        return;

    for (uint32_t i = 0; i < count; i++)
    {
        float* position = reinterpret_cast<float*>(vertices + size_t(i) * stride);
        float x = position[0];
        float y = position[1];

        position[0] = x * m[0] + y * m[1] + m[2];
        position[1] = x * m[3] + y * m[4] + m[5];
    }
}

// VR: the game's state a draw into the HUD panel's texture changes.
struct VRHudDrawSavedState
{
    GuestSurface* renderTarget;
    bool alphaBlendEnable;
    RenderBlend srcBlend;
    RenderBlend destBlend;
    RenderBlendOperation blendOp;
    RenderBlend srcBlendAlpha;
    RenderBlend destBlendAlpha;
    RenderBlendOperation blendOpAlpha;
    uint32_t colorWriteEnable;
};

static VRHudDrawSavedState g_vrHudDrawSavedState;

// A colour blend factor for alpha (D3D12 refuses colour factors there).
static RenderBlend ToVRAlphaBlendFactor(RenderBlend factor)
{
    switch (factor)
    {
    case RenderBlend::SRC_COLOR:
        return RenderBlend::SRC_ALPHA;
    case RenderBlend::INV_SRC_COLOR:
        return RenderBlend::INV_SRC_ALPHA;
    case RenderBlend::DEST_COLOR:
        return RenderBlend::DEST_ALPHA;
    case RenderBlend::INV_DEST_COLOR:
        return RenderBlend::INV_DEST_ALPHA;
    default:
        return factor;
    }
}

// VR: the draw being made goes into the HUD panel's texture (until
// EndVRHudDraw). The texture holds colours premultiplied by their coverage,
// with the coverage in alpha, so that it can be laid over any picture.
//
// cover: the draw is also drawn as the game made it, into the back buffer; in
// the texture, only what it leaves of what is under it (its destination
// factor) is applied, so a fade fades the HUD drawn before it as well. False
// when that leaves the HUD as it is.
static bool BeginVRHudDraw(bool cover)
{
    auto& s = g_pipelineState;
    RenderBlend destBlend = s.alphaBlendEnable ? s.destBlend : RenderBlend::ZERO;
    bool minMax = s.alphaBlendEnable && (s.blendOp == RenderBlendOperation::MIN || s.blendOp == RenderBlendOperation::MAX);

    if (cover && (!g_vrHudUsed || s.colorWriteEnable == 0 || destBlend == RenderBlend::ONE || minMax))
        return false;

    auto& saved = g_vrHudDrawSavedState;
    saved.renderTarget = g_renderTarget;
    saved.alphaBlendEnable = s.alphaBlendEnable;
    saved.srcBlend = s.srcBlend;
    saved.destBlend = s.destBlend;
    saved.blendOp = s.blendOp;
    saved.srcBlendAlpha = s.srcBlendAlpha;
    saved.destBlendAlpha = s.destBlendAlpha;
    saved.blendOpAlpha = s.blendOpAlpha;
    saved.colorWriteEnable = s.colorWriteEnable;

    if (cover)
    {
        s.alphaBlendEnable = true;
        s.srcBlend = RenderBlend::ZERO;
        s.destBlend = destBlend;
        s.blendOp = RenderBlendOperation::ADD;
        s.srcBlendAlpha = RenderBlend::ZERO;
        s.destBlendAlpha = ToVRAlphaBlendFactor(destBlend);
        s.blendOpAlpha = RenderBlendOperation::ADD;
        s.colorWriteEnable = uint32_t(RenderColorWriteEnable::ALL);
    }
    else
    {
        // Coverage: what the draw lays over the texture, unless it adds light.
        if (s.alphaBlendEnable && !minMax)
        {
            bool additive = destBlend == RenderBlend::ONE;
            s.srcBlendAlpha = additive ? RenderBlend::ZERO : RenderBlend::ONE;
            s.destBlendAlpha = additive ? RenderBlend::ONE : ToVRAlphaBlendFactor(destBlend);
            s.blendOpAlpha = RenderBlendOperation::ADD;
        }

        if (s.colorWriteEnable != 0)
            s.colorWriteEnable |= uint32_t(RenderColorWriteEnable::ALPHA);
    }

    ClearVRHud();

    g_renderTarget = g_vrHudSurface.get();
    g_dirtyStates.renderTargetAndDepthStencil = true;
    g_dirtyStates.pipelineState = true;
    return true;
}

static void EndVRHudDraw()
{
    auto& s = g_pipelineState;
    const auto& saved = g_vrHudDrawSavedState;
    g_renderTarget = saved.renderTarget;
    s.alphaBlendEnable = saved.alphaBlendEnable;
    s.srcBlend = saved.srcBlend;
    s.destBlend = saved.destBlend;
    s.blendOp = saved.blendOp;
    s.srcBlendAlpha = saved.srcBlendAlpha;
    s.destBlendAlpha = saved.destBlendAlpha;
    s.blendOpAlpha = saved.blendOpAlpha;
    s.colorWriteEnable = saved.colorWriteEnable;

    g_dirtyStates.renderTargetAndDepthStencil = true;
    g_dirtyStates.pipelineState = true;
}

static void FlushRenderStateForRenderThread();

#ifdef MARATHON_RECOMP_OPENXR
static_assert(CONDITIONAL_SURVEY_MAX == VR_STEREO_SURVEY_STRIDE);

static void SetVREyeMode(uint32_t eyeMode)
{
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.vrEyeMode, eyeMode);
}

// Single-pass stereo: how the draw reaches the eyes with the targets bound.
// Both eyes need a layer each in every target; a render target and a depth
// surface of different layers are drawn for the left eye only.
static VRStereoDraw GetVRStereoDraw()
{
    auto renderTarget = g_pipelineState.colorWriteEnable ? g_renderTarget : nullptr;
    auto depthStencil = g_pipelineState.zEnable || g_pipelineState.stencilEnable ? g_depthStencil : nullptr;
    uint32_t colorLayers = renderTarget != nullptr ? GetVRSurfaceLayerCount(renderTarget) : 2;
    uint32_t depthLayers = depthStencil != nullptr ? GetVRSurfaceLayerCount(depthStencil) : 2;
    bool mismatch = renderTarget != nullptr && depthStencil != nullptr && colorLayers != depthLayers;

    VRStereoDraw draw = VRStereoDraw::LeftEye;

    if (!mismatch && std::min(colorLayers, depthLayers) >= 2)
        draw = g_vrDraw.eachEye ? VRStereoDraw::EachEye : VRStereoDraw::BothEyes;

    VRNoteStereoDraw(draw, mismatch);
    return draw;
}
#endif

// Flushes the render state and draws for the eyes the draw reaches: the pass's
// eye, or in single-pass stereo both (GetVRStereoDraw), each with its eye mode.
// draw(instanceCount) makes the draw; prepareEye(eye) sets a DrawPrimitiveUP's
// vertices up for the eye.
template<typename Draw, typename PrepareEye>
static void DrawForVREyes(const Draw& draw, const PrepareEye& prepareEye)
{
#ifdef MARATHON_RECOMP_OPENXR
    if (g_vrSinglePass)
    {
        VRStereoDraw stereoDraw = GetVRStereoDraw();

        // Patched for an eye: a block of vertex constants per eye.
        g_vrConstantBlockPerEye = stereoDraw != VRStereoDraw::LeftEye && (g_vrDraw.eyes[0].patch || g_vrDraw.eyes[1].patch);
        uint32_t shared = g_vrConstantBlockPerEye ? 0 : VR_STEREO_SHARED_VERTEX_CONSTANTS;

        switch (stereoDraw)
        {
        case VRStereoDraw::BothEyes:
            SetVREyeMode(VR_STEREO_EYE_MODE_PARITY | VR_STEREO_LAYERED | shared);
            prepareEye(0);
            FlushRenderStateForRenderThread();
            draw(2);
            break;

        case VRStereoDraw::EachEye:
            for (uint32_t eye = 0; eye < 2; eye++)
            {
                if (g_vrDraw.eyes[eye].skip)
                    continue;

                SetVREyeMode(eye | VR_STEREO_LAYERED | shared);
                prepareEye(eye);
                FlushRenderStateForRenderThread();
                draw(1);
            }
            break;

        default:
            if (g_vrDraw.eyes[0].skip)
                break;

            SetVREyeMode(0);
            prepareEye(0);
            FlushRenderStateForRenderThread();
            draw(1);
            break;
        }

        return;
    }
#endif

    prepareEye(0);
    FlushRenderStateForRenderThread();
    draw(1);
}

// Draws without vertices of their own to prepare per eye.
static void KeepVRVertices(uint32_t eye)
{
}

// Flushes the render state and draws, along the draw's VR route.
template<typename Draw, typename PrepareEye>
static void DrawWithVRRoute(VRDrawRoute route, const Draw& draw, const PrepareEye& prepareEye)
{
    if (route == VRDrawRoute::Skip)
        return;

    // Into the HUD panel's texture, which has one layer.
    if (route == VRDrawRoute::Hud)
    {
        BeginVRHudDraw(false);
        DrawForVREyes(draw, prepareEye);
        EndVRHudDraw();
        return;
    }

    DrawForVREyes(draw, prepareEye);

    if (route == VRDrawRoute::DrawAndHud && BeginVRHudDraw(true))
    {
        DrawForVREyes(draw, prepareEye);
        EndVRHudDraw();
    }
}

static constexpr int32_t COMMON_DEPTH_BIAS_VALUE = static_cast<int32_t>((1 << 24) * 0.002f);
static constexpr float COMMON_SLOPE_SCALED_DEPTH_BIAS_VALUE = 1.0f;

static void FlushRenderStateForRenderThread()
{
    auto renderTarget = g_pipelineState.colorWriteEnable ? g_renderTarget : nullptr;
    auto depthStencil = g_pipelineState.zEnable || g_pipelineState.stencilEnable ? g_depthStencil : nullptr;

    bool foundAny = PopulateBarriersForStretchRect(renderTarget, depthStencil);

    auto aliasesBoundStorage = [&](const GuestSurface* surface)
    {
        return surface != renderTarget && surface != depthStencil &&
            (SharesStorage(surface, renderTarget) || SharesStorage(surface, depthStencil));
    };

    for (const auto surface : g_pendingSurfaceCopies)
    {
        if (aliasesBoundStorage(surface))
        {
            bool isDepthStencil = RenderFormatIsDepth(surface->format);
            foundAny |= PopulateBarriersForStretchRect(isDepthStencil ? nullptr : surface, isDepthStencil ? surface : nullptr);
        }
    }

    for (const auto surface : g_pendingResolves)
    {
        bool isDepthStencil = RenderFormatIsDepth(surface->format);
        foundAny |= PopulateBarriersForStretchRect(isDepthStencil ? nullptr : surface, isDepthStencil ? surface : nullptr);
    }

    if (foundAny)
    {
        FlushBarriers();
        ExecutePendingStretchRectCommands(renderTarget, depthStencil);

        for (const auto surface : g_pendingSurfaceCopies)
        {
            if (aliasesBoundStorage(surface))
            {
                bool isDepthStencil = RenderFormatIsDepth(surface->format);
                ExecutePendingStretchRectCommands(isDepthStencil ? nullptr : surface, isDepthStencil ? surface : nullptr);
            }
        }

        for (const auto surface : g_pendingResolves)
        {
            bool isDepthStencil = RenderFormatIsDepth(surface->format);
            ExecutePendingStretchRectCommands(isDepthStencil ? nullptr : surface, isDepthStencil ? surface : nullptr);
        }
    }

    if (!g_pendingResolves.empty())
        g_pendingResolves.clear();

    AddBarrier(renderTarget, RenderTextureLayout::COLOR_WRITE);
    AddBarrier(depthStencil, RenderTextureLayout::DEPTH_WRITE);

    FlushBarriers();

    SetFramebuffer(renderTarget, depthStencil, false);
    ApplyDeferredVariantClears(renderTarget, depthStencil);
    FlushViewport();

    auto& commandList = g_commandLists[g_frame];

    // D3D12 resets depth bias values to the pipeline values, even if they are dynamic.
    // We can reduce unnecessary calls by making common depth bias values part of the pipeline.
    if (g_capabilities.dynamicDepthBias && g_backend == Backend::D3D12)
    {
        bool useDepthBias = (g_depthBias != 0) || (g_slopeScaledDepthBias != 0.0f);

        int32_t depthBias = useDepthBias ? COMMON_DEPTH_BIAS_VALUE : 0;
        float slopeScaledDepthBias = useDepthBias ? COMMON_SLOPE_SCALED_DEPTH_BIAS_VALUE : 0.0f;

        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.depthBias, depthBias);
        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.slopeScaledDepthBias, slopeScaledDepthBias);
    }

    if (g_dirtyStates.pipelineState)
    {
        commandList->setPipeline(CreateGraphicsPipelineInRenderThread(g_pipelineState));

        // D3D12 resets the depth bias values. Check if they need to be set again.
        if (g_capabilities.dynamicDepthBias && g_backend == Backend::D3D12)
            g_dirtyStates.depthBias = (g_depthBias != g_pipelineState.depthBias) || (g_slopeScaledDepthBias != g_pipelineState.slopeScaledDepthBias);
    }

    if (g_dirtyStates.depthBias && g_capabilities.dynamicDepthBias)
        commandList->setDepthBias(g_depthBias, 0.0f, g_slopeScaledDepthBias);

    // VR: the registers the shaders declare (all of them without partial
    // uploads). A shader reading registers the last upload lacks gets a new one.
    const uint64_t* vertexConstantMask = GetVRConstantMask(g_pipelineState.vertexShader);
    const uint64_t* pixelConstantMask = GetVRConstantMask(g_pipelineState.pixelShader);

    if (!IsVRConstantSubset(vertexConstantMask, g_vrUploadedVertexConstants))
        g_dirtyStates.vertexShaderConstants = true;

    if (!IsVRConstantSubset(pixelConstantMask, g_vrUploadedPixelConstants))
        g_dirtyStates.pixelShaderConstants = true;

    bool timeConstantUploads = Config::VRDiagnostics && (g_dirtyStates.vertexShaderConstants || g_dirtyStates.pixelShaderConstants);
    auto constantUploadStart = timeConstantUploads ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

    if (g_dirtyStates.vertexShaderConstants)
    {
        constexpr uint32_t RegisterCount = std::size(g_vertexShaderConstants) / 4;

        // VR: this draw's camera patch, on a copy (video_vr.cpp); in
        // single-pass stereo, a block per eye, each with its eye's patch.
        static uint32_t patchedConstants[std::size(g_vertexShaderConstants)];
        uint32_t blockCount = g_vrConstantBlockPerEye ? 2 : 1;

        auto vertexShaderConstants = g_uploadAllocators[g_frame].allocate(sizeof(g_vertexShaderConstants) * blockCount, 0x100);
        auto destination = reinterpret_cast<uint32_t*>(vertexShaderConstants.memory);

        for (uint32_t eye = 0; eye < blockCount; eye++, destination += std::size(g_vertexShaderConstants))
        {
            const uint32_t* source = g_vertexShaderConstants;

            if (g_vrDraw.eyes[eye].patch)
            {
                CopyShaderConstants<false>(patchedConstants, g_vertexShaderConstants, vertexConstantMask, RegisterCount);
                VRPatchVertexConstants(g_vertexShaderConstants, patchedConstants, eye);
                source = patchedConstants;
            }

            CopyShaderConstants<true>(destination, source, vertexConstantMask, RegisterCount);
        }

        g_vrPatchedConstantsBound = g_vrConstantBlockPerEye || g_vrDraw.eyes[0].patch;
        memcpy(g_vrUploadedVertexConstants, vertexConstantMask, sizeof(g_vrUploadedVertexConstants));

        if (timeConstantUploads)
            g_renderConstantUploadKB += GetShaderConstantKB(vertexConstantMask, RegisterCount) * blockCount;

        SetRootDescriptor(vertexShaderConstants, 0);
    }

    if (g_dirtyStates.pixelShaderConstants)
    {
        constexpr uint32_t RegisterCount = std::size(g_pixelShaderConstants) / 4;

        auto pixelShaderConstants = g_uploadAllocators[g_frame].allocate(sizeof(g_pixelShaderConstants), 0x100);
        CopyShaderConstants<true>(reinterpret_cast<uint32_t*>(pixelShaderConstants.memory), g_pixelShaderConstants, pixelConstantMask, RegisterCount);
        memcpy(g_vrUploadedPixelConstants, pixelConstantMask, sizeof(g_vrUploadedPixelConstants));

        if (timeConstantUploads)
            g_renderConstantUploadKB += GetShaderConstantKB(pixelConstantMask, RegisterCount);

        SetRootDescriptor(pixelShaderConstants, 1);
    }

    if (timeConstantUploads)
        g_renderConstantUploadMs += GetMillisecondsSince(constantUploadStart, std::chrono::steady_clock::now());

    if (g_dirtyStates.sharedConstants)
    {
        const SharedConstants* shared = &g_sharedConstants;

        // VR: the clip plane through this draw's camera patch, on a copy.
        SharedConstants patchedShared;

        if (g_vrPatchClipPlane || g_vrSinglePass)
        {
            patchedShared = g_sharedConstants;
            bool perEye = false;

        #ifdef MARATHON_RECOMP_OPENXR
            // Single-pass stereo's shaders read each eye's clip plane, through
            // the eye's patch.
            perEye = g_vrSinglePass;

            if (perEye)
            {
                for (uint32_t eye = 0; eye < 2; eye++)
                {
                    memcpy(patchedShared.vrClipPlanes[eye], patchedShared.clipPlane, sizeof(patchedShared.vrClipPlanes[eye]));

                    if (g_vrPatchClipPlane && g_vrDraw.eyes[eye].patch)
                        VRPatchClipPlane(patchedShared.vrClipPlanes[eye], eye);
                }
            }
        #endif

            if (!perEye && g_vrPatchClipPlane && g_vrDraw.eyes[0].patch)
                VRPatchClipPlane(patchedShared.clipPlane, 0);

            shared = &patchedShared;
        }

        g_vrPatchedClipPlaneBound = g_vrPatchClipPlane;

        auto sharedConstants = g_uploadAllocators[g_frame].allocate<false>(shared, sizeof(g_sharedConstants), 0x100);
        SetRootDescriptor(sharedConstants, 2);
    }

    if (g_dirtyStates.vertexStreamFirst <= g_dirtyStates.vertexStreamLast)
    {
        commandList->setVertexBuffers(
            g_dirtyStates.vertexStreamFirst,
            g_vertexBufferViews + g_dirtyStates.vertexStreamFirst,
            g_dirtyStates.vertexStreamLast - g_dirtyStates.vertexStreamFirst + 1,
            g_inputSlots + g_dirtyStates.vertexStreamFirst);
    }

    if (g_dirtyStates.indices && (g_backend == Backend::D3D12 || g_indexBufferView.buffer.ref != nullptr))
        commandList->setIndexBuffer(&g_indexBufferView);

    g_dirtyStates = DirtyStates(false);
}

static void SetPrimitiveType(uint32_t primitiveType)
{
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.primitiveTopology, ConvertPrimitiveType(primitiveType));
}

static void ProcRenderCommand(const RenderCommands::DrawPrimitive& args)
{
    SetPrimitiveType(args.primitiveType);

    DrawWithVRRoute(PrepareVRDraw(), [&](uint32_t instanceCount)
        {
            g_commandLists[g_frame]->drawInstanced(args.primitiveCount, instanceCount, args.startVertex, 0);
        }, KeepVRVertices);
}

static void ProcRenderCommand(const RenderCommands::DrawIndexedPrimitive& args)
{
    SetPrimitiveType(args.primitiveType);

    DrawWithVRRoute(PrepareVRDraw(), [&](uint32_t instanceCount)
        {
            g_commandLists[g_frame]->drawIndexedInstanced(args.primCount, instanceCount, args.startIndex, args.baseVertexIndex, 0);
        }, KeepVRVertices);
}

static void ProcRenderCommand(const RenderCommands::DrawPrimitiveUP& args)
{
    SetPrimitiveType(args.primitiveType);
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.vertexStrides[0], static_cast<uint8_t>(args.vertexStreamZeroStride));

    auto allocation = g_uploadAllocators[g_frame].allocate<true>(reinterpret_cast<const uint32_t*>(args.vertexStreamZeroData), args.vertexStreamZeroSize, 0x4);

    auto& vertexBufferView = g_vertexBufferViews[0];
    vertexBufferView.size = args.primitiveCount * args.vertexStreamZeroStride;
    vertexBufferView.buffer = allocation.buffer->at(allocation.offset);
    g_inputSlots[0].stride = args.vertexStreamZeroStride;
    g_dirtyStates.vertexStreamFirst = 0;

    uint32_t indexCount = 0;

    if (args.primitiveType == D3DPT_QUADLIST)
        indexCount = g_quadIndexData.prepare(args.primitiveCount);
    else if (!g_capabilities.triangleFan && args.primitiveType == D3DPT_TRIANGLEFAN)
        indexCount = g_triangleFanIndexData.prepare(args.primitiveCount);

    VRDrawRoute route = PrepareVRDraw(&args);

    // VR: each eye drawn gets the vertices, or their copy transformed for it.
    auto prepareEye = [&](uint32_t eye)
        {
            const auto& drawEye = g_vrDraw.eyes[eye];
            RenderBufferReference buffer = allocation.buffer->at(allocation.offset);

            if (drawEye.transformVertices)
            {
                auto transformed = g_uploadAllocators[g_frame].allocate<true>(reinterpret_cast<const uint32_t*>(args.vertexStreamZeroData), args.vertexStreamZeroSize, 0x4);
                TransformVRVertices(transformed.memory, args.primitiveCount, args.vertexStreamZeroStride, drawEye.vertexTransform);
                buffer = transformed.buffer->at(transformed.offset);
            }

            vertexBufferView.buffer = buffer;
            g_dirtyStates.vertexStreamFirst = 0;
        };

    DrawWithVRRoute(route, [&](uint32_t instanceCount)
        {
            if (indexCount != 0)
                g_commandLists[g_frame]->drawIndexedInstanced(indexCount, instanceCount, 0, 0, 0);
            else
                g_commandLists[g_frame]->drawInstanced(args.primitiveCount, instanceCount, 0, 0);
        }, prepareEye);
}

static void ProcRenderCommand(const RenderCommands::SetVertexDeclaration& args)
{
    if (args.vertexDeclaration != nullptr)
    {
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.swappedTexcoords, args.vertexDeclaration->swappedTexcoords);
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.swappedNormals, args.vertexDeclaration->swappedNormals);
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.swappedBinormals, args.vertexDeclaration->swappedBinormals);
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.swappedTangents, args.vertexDeclaration->swappedTangents);
        SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.swappedBlendWeights, args.vertexDeclaration->swappedBlendWeights);

        uint32_t specConstants = g_pipelineState.specConstants;
        if (args.vertexDeclaration->hasR11G11B10Normal)
            specConstants |= SPEC_CONSTANT_R11G11B10_NORMAL;
        else
            specConstants &= ~SPEC_CONSTANT_R11G11B10_NORMAL;

        SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.specConstants, specConstants);
    }
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.vertexDeclaration, args.vertexDeclaration);
}

static void ProcRenderCommand(const RenderCommands::SetVertexShader& args)
{
    GuestShader* shader = args.shader;
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.vertexShader, shader);
}

static void ProcRenderCommand(const RenderCommands::SetStreamSource& args)
{
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.vertexStrides[args.index], static_cast<uint8_t>(args.buffer != nullptr ? args.stride : 0));

    bool dirty = false;

    SetDirtyValue(dirty, g_vertexBufferViews[args.index].buffer, args.buffer != nullptr ? args.buffer->buffer->at(args.offset) : RenderBufferReference{});
    SetDirtyValue(dirty, g_vertexBufferViews[args.index].size, args.buffer != nullptr ? (args.buffer->dataSize - args.offset) : 0u);
    SetDirtyValue(dirty, g_inputSlots[args.index].stride, args.buffer != nullptr ? args.stride : 0u);

    if (dirty)
    {
        g_dirtyStates.vertexStreamFirst = std::min<uint8_t>(g_dirtyStates.vertexStreamFirst, args.index);
        g_dirtyStates.vertexStreamLast = std::max<uint8_t>(g_dirtyStates.vertexStreamLast, args.index);
    }
}

static void ProcRenderCommand(const RenderCommands::SetIndices& args)
{
    SetDirtyValue(g_dirtyStates.indices, g_indexBufferView.buffer, args.buffer != nullptr ? args.buffer->buffer->at(0) : RenderBufferReference{});
    SetDirtyValue(g_dirtyStates.indices, g_indexBufferView.format, args.buffer != nullptr ? args.buffer->format : RenderFormat::R16_UINT);
    SetDirtyValue(g_dirtyStates.indices, g_indexBufferView.size, args.buffer != nullptr ? args.buffer->dataSize : 0u);
}

static void ProcRenderCommand(const RenderCommands::SetPixelShader& args)
{
    GuestShader* shader = args.shader;
    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.pixelShader, shader);
}

static void ProcRenderCommand(const RenderCommands::SetConditionalSurvey& args)
{
    if (args.enabled)
    {
        // Clear previous survey result first.
        auto uploadBuffer = g_device->createBuffer(RenderBufferDesc::UploadBuffer(sizeof(uint32_t)));
        memset(uploadBuffer->map(), 0, sizeof(uint32_t));
        uploadBuffer->unmap();

        auto& commandList = g_commandLists[g_frame];
        commandList->barriers(RenderBarrierStage::COPY, RenderBufferBarrier(g_conditionalSurveyBuffer.get(), RenderBufferAccess::WRITE));
        commandList->copyBufferRegion(g_conditionalSurveyBuffer->at(args.index * sizeof(uint32_t)), uploadBuffer->at(0), sizeof(uint32_t));

        // Single-pass stereo: the right eye's slot too.
        if (g_vrSinglePass)
            commandList->copyBufferRegion(g_conditionalSurveyBuffer->at((args.index + CONDITIONAL_SURVEY_MAX) * sizeof(uint32_t)), uploadBuffer->at(0), sizeof(uint32_t));
        commandList->barriers(RenderBarrierStage::GRAPHICS, RenderBufferBarrier(g_conditionalSurveyBuffer.get(), RenderBufferAccess::READ | RenderBufferAccess::WRITE));

        g_tempBuffers[g_frame].emplace_back(std::move(uploadBuffer));
    }

    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.enableConditionalSurvey, args.enabled);
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.conditionalSurveyIndex, args.index);
}

static void ProcRenderCommand(const RenderCommands::SetConditionalRendering& args)
{
    uint32_t specConstants = g_pipelineState.specConstants;
    if (args.enabled)
        specConstants |= SPEC_CONSTANT_CONDITIONAL_RENDERING;
    else
        specConstants &= ~SPEC_CONSTANT_CONDITIONAL_RENDERING;

    SetDirtyValue(g_dirtyStates.pipelineState, g_pipelineState.specConstants, specConstants);
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.conditionalRenderingIndex, args.index);
}

static void ProcRenderCommand(const RenderCommands::SetClipPlane& args)
{
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.clipPlane[0], args.plane[0]);
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.clipPlane[1], args.plane[1]);
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.clipPlane[2], args.plane[2]);
    SetDirtyValue(g_dirtyStates.sharedConstants, g_sharedConstants.clipPlane[3], args.plane[3]);
}

static void ProcRenderCommand(const RenderCommands::VRSetCamera& args)
{
    VRProcSetCamera(args.slot);
}

static void ProcRenderCommand(const RenderCommands::VRBeginPass& args)
{
    VRProcBeginPass(args.cameraIndex, args.modeFlags, args.passFlags, args.cutscene, args.movie, args.mainMenu);
}

static void ProcRenderCommand(const RenderCommands::VREndPass& args)
{
    VRProcEndPass();
}
// VR: a command of the frame being recorded (g_vrRecording), before it runs.
static void RecordVRCommand(const RenderCommand& command)
{
    // Run once only: resources are destroyed and pipelines added once, texture
    // uploads are recorded as they run (VRReplayUpload), and the frame's ends
    // are its own.
    if (std::holds_alternative<RenderCommands::DestructResource>(command) ||
        std::holds_alternative<RenderCommands::UnlockTextureRect>(command) ||
        std::holds_alternative<RenderCommands::AddPipeline>(command) ||
        std::holds_alternative<RenderCommands::BeginCommandList>(command) ||
        std::holds_alternative<RenderCommands::ExecuteCommandList>(command))
    {
        return;
    }

    g_vrRecordedCommands.push_back(command);
}

static void ReplayVRCommands()
{
    for (const auto& command : g_vrRecordedCommands)
        std::visit([](const auto& cmd) { ProcRenderCommand(cmd); }, command);
}

static HostThread g_renderThread("Render Thread", []
    {
        HostThread::SetCurrentThreadPriority(HostThreadPriority::High);

        std::unique_ptr<GuestThreadContext> ctx;
        RenderCommand commands[32];

        while (true)
        {
            size_t count = g_renderQueue.wait_dequeue_bulk(commands, std::size(commands));
            g_renderBatchStart = std::chrono::steady_clock::now();

            if (ctx == nullptr)
                ctx = std::make_unique<GuestThreadContext>(0);

            for (size_t i = 0; i < count; i++)
            {
                if (g_vrRecording)
                    RecordVRCommand(commands[i]);

                std::visit([](const auto& cmd) { ProcRenderCommand(cmd); }, commands[i]);
            }

            g_renderBusyMs += GetMillisecondsSince(g_renderBatchStart, std::chrono::steady_clock::now());
        }
    });

void VideoConfigValueChangedCallback(const IConfigDef* config)
{
    // VR: the headset images are replaced between frames (see Video::Present).
    if (config == &Config::VRRenderScale)
        VR::SetRenderScale(Config::VRRenderScale);

    // Config options that require internal resolution resize
    Video::s_needsResize |=
        config == &Config::AspectRatio ||
        config == &Config::ResolutionScale ||
        config == &Config::AntiAliasing ||
        config == &Config::ShadowResolution ||
        config == &Config::ReflectionResolution;

    // Config options that require pipeline recompilation
    bool shouldRecompile =
        config == &Config::AntiAliasing ||
        config == &Config::TransparencyAntiAliasing ||
        config == &Config::RadialBlur;

    if (shouldRecompile)
        EnqueuePipelineRecompilation();
}

GUEST_FUNCTION_HOOK(sub_8253EC98, CreateDevice);

GUEST_FUNCTION_HOOK(sub_825586B0, Video::Present);
GUEST_FUNCTION_HOOK(sub_82543B58, GetBackBuffer);
GUEST_FUNCTION_HOOK(sub_82543BA0, GetDepthStencil);

GUEST_FUNCTION_STUB(sub_8253EB38);
GUEST_FUNCTION_STUB(sub_8253EB78);
GUEST_FUNCTION_STUB(sub_82543BE0); // SetGammaRamp
GUEST_FUNCTION_STUB(sub_82543C68); // SetGammaRamp
GUEST_FUNCTION_STUB(sub_82547278); // Set shader allocation
GUEST_FUNCTION_STUB(sub_8272FAD0);
GUEST_FUNCTION_STUB(sub_82558E00);
GUEST_FUNCTION_STUB(sub_82559928);
GUEST_FUNCTION_STUB(sub_82559C18);
GUEST_FUNCTION_STUB(sub_82700C18); // D3DXFilterTexture
GUEST_FUNCTION_STUB(sub_8253EAE0);
GUEST_FUNCTION_STUB(sub_8254D598); // BeginConditional
GUEST_FUNCTION_STUB(sub_8254D7B0); // BeginConditional
GUEST_FUNCTION_STUB(sub_8254D9D0); // BeginConditional
GUEST_FUNCTION_STUB(sub_8254DB90); // BeginConditional
GUEST_FUNCTION_STUB(sub_8254DD40); // SetScreenExtentQueryMode
