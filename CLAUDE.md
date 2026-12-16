# CLAUDE.md

Guidance for working in this repository.

## What this is

**Marathon Recompiled** is a native PC port of the Xbox 360 version of *Sonic the Hedgehog* (2006), made by **static recompilation**:
- The game's PowerPC executable is translated ahead of time to C++ by XenonRecomp.
- Its Xenos shaders are translated to HLSL, then to DXIL and SPIR-V (plus Metal AIR on macOS) by XenosRecomp.

The C++ in `MarathonRecomp/` is the host runtime: an Xbox kernel and XAM shim, a D3D9-style GPU layer over modern APIs, input, audio, UI, and the patches that hook the recompiled game code. The game runs on Sonicteam's "SoX" engine.

**Fork status:**
- This repo is `iChris4/MarathonRecompVR`, forked from `sonicnext-dev/MarathonRecomp`. The remotes are `origin` (the fork) and `upstream`.
- Work happens on `main`, based on upstream `92f38eb`.
- OpenXR support is being added in phases, ported from `iChris4/UnleashedRecompVR`, the same work on *Sonic Unleashed*, checked out at `C:\Users\Christophe\Documents\UnleashedRecompVR`. See "VR (OpenXR)" at the end.

No game assets are in the repo. The build needs files from a legally owned copy of the game (see below).

## Build

### Required game files (not committed)
Put these in `MarathonRecompLib/private/`, which is gitignored:
- `default.xex`, from `game/`;
- `shader.arc`, from `game/xenon/archives/`;
- `shader_lt.arc`, from `game/xenon/archives/`.

Without them, the recompilation steps fail and nothing builds. No title update (`.xexp`) is used.

On this machine they come from the install at `C:\Users\Christophe\Documents\MarathonRecomp-Windows-x64`. That install is also the game data directory to run from.

### Windows (primary platform here)
- **Requirements:** Visual Studio 2022 with "Desktop development with C++", "C++ Clang Compiler for Windows" (clang-cl and lld-link), and "C++ CMake tools".
- **Presets:** `CMakePresets.json` uses Ninja with `clang-cl` and the bundled vcpkg (`thirdparty/vcpkg`, baseline `9e593bb`, static triplet `x64-windows-static`).
- **Commands**, from a VS Developer prompt:
  ```
  cmake . --preset x64-Clang-RelWithDebInfo     # or x64-Clang-Debug / x64-Clang-Release (Release = LTO)
  cmake --build ./out/build/x64-Clang-RelWithDebInfo --target MarathonRecomp
  ```
- **Output:** `out/build/<preset>/MarathonRecomp/MarathonRecomp.exe`. The post-build step copies `D3D12/D3D12Core.dll`, `dxcompiler.dll` and `dxil.dll` next to it.
- **Preset choice:** use `RelWithDebInfo` while iterating.

**Known build issues on this machine:**
- **System32 missing from PATH.** Shells started outside a VS prompt may lack System32 and `vswhere.exe` on `PATH`, and `vcvars64.bat` then can't find the Windows SDK: CMake's compiler check fails with `lld-link: could not open 'kernel32.lib'`. Before calling `vcvars64.bat`, prepend:
  - `%SystemRoot%\System32`, `%SystemRoot%`, `%SystemRoot%\System32\Wbem` and `%SystemRoot%\System32\WindowsPowerShell\v1.0`;
  - `C:\Program Files (x86)\Microsoft Visual Studio\Installer`.

  Then put VS's own CMake, Ninja and `VC\Tools\Llvm\x64\bin` first on `PATH`. If a configure has already failed this way, delete `out/build/<preset>` before retrying.
- **vcpkg's pkg-config download is broken.** vcpkg fetches pkg-config through msys2, whose packages return 404. Use an existing pkgconf instead: set `PKG_CONFIG` to `C:\Users\Christophe\Documents\UnleashedRecompVR\thirdparty\vcpkg\downloads\tools\pkgconf-mingw\mingw64\bin\pkg-config.exe`, plus `VCPKG_KEEP_ENV_VARS=PKG_CONFIG`.
- **Calling cmd from PowerShell:** call `cmd.exe` by its full path (`$env:SystemRoot\System32\cmd.exe`). Plain `cmd` may not resolve.

### Build cost
- **First build:** slow. XenonRecomp writes 146 `ppc_recomp.N.cpp` files, and XenosRecomp compiles every shader from both archives.
- **Editing `MarathonRecompLib/config/Marathon.toml.in`** re-runs XenonRecomp and regenerates all of `ppc/`.
- **Editing `MarathonRecomp/`** only rebuilds the runtime.

### Running
- **Game data:** the data directory must contain `game/`, and optionally DLC, as an install made with a release build's installer.
- **Working directory:** by default the exe changes its working directory to its own folder. Run from the install directory with `--use-cwd`.
- **CLI flags** (`main.cpp`):

  | Flag | Effect |
  |---|---|
  | `--install` | force the installer |
  | `--install-dlc` | force the installer to add DLC |
  | `--install-check` | run an integrity check |
  | `--use-cwd` | keep the current working directory |
  | `--graphics-api-retry` | try the other graphics API |
  | `--skip-logos` | skip the start-up logos |
  | `--sdl-video-driver <name>` | choose the SDL video driver |
  | `--vr` | turn on VR |

- **User data:** `%APPDATA%\MarathonRecomp\` (`config.toml`, saves). The logger prints only to the console, so `ShowConsole = true` is set in `[System]` on this machine.

### Tests
There is no test suite. Validation means building and running the game.

## Repository layout

```
MarathonRecompLib/         Build-time recompilation of the game → static lib
  config/Marathon.toml.in    XenonRecomp config: function bounds, ABI helper addresses, ~176 mid-asm hooks
  config/switch_table.toml   jump tables (rarely touched)
  private/                   game binaries (gitignored)
  shader/shader_cache.h      header for the GENERATED shader cache
  (generated ppc/ and shader_cache.cpp live in out/build/<preset>/MarathonRecompLib/generated/)
MarathonRecomp/            Host runtime (the executable)
  main.cpp                   startup: flags → config → installer check → mods → kernel → XEX → video → guest thread
  app.cpp/.h                 App:: global state, AppMarathon and DocMarathonState::Update hooks
  api/                       reverse-engineered game layouts (in-tree): Sonicteam::, Sonicteam::SoX::, Chao, Kaim, ...
  kernel/                    Xbox kernel/XAM shims, memory, heap, file IO
  gpu/                       renderer (see below), host shaders in gpu/shader/hlsl (+ msl for Metal)
  patches/                   game behaviour patches (camera, aspect ratio, CSD, loading, movies, pause, video...)
  ui/                        custom ImGui UI (options menu, installer wizard, achievements, messages)
  user/                      config system (config_def.h), achievements, paths
  locale/                    localisation tables (locale.cpp, config_locale.cpp)
  hid/                       SDL3 input: HID manager, peripherals (gamepad, keyboard, mouse), users
  xr/                        OpenXR VR mode (see VR section)
MarathonRecompResources/   SUBMODULE: images, fonts, sounds embedded via BIN2C
tools/                     XenonRecomp (sonicnext-dev fork), XenosRecomp (iChris4 fork, see VR), submodules; u8extract, ...
thirdparty/                plume (RHI: D3D12/Vulkan/Metal), SDL3, SDL_mixer, imgui, implot, vcpkg, ffmpeg-core...
```

Both libraries build with `-fno-strict-aliasing` and strict floating point. Keep these flags: the recompiled code depends on them.

## How game code is modified

**The guest.** The guest is a 32-bit big-endian PowerPC program. Each guest function `0x8XXXXXXX` becomes `sub_8XXXXXXX(PPCContext& ctx, uint8_t* base)`:
- arguments travel in `ctx.r3..r10` and `ctx.f1..`;
- the return value goes back in `ctx.r3` or `ctx.f1`;
- `base` is the guest memory base.

There are three ways to hook:
1. **Override a function, keeping the original callable:**
   ```cpp
   // Sonicteam::DocMarathonState::Update   <- comment with the game's symbol name
   PPC_FUNC_IMPL(__imp__sub_825EA610);
   PPC_FUNC(sub_825EA610)
   {
       // pre-logic
       __imp__sub_825EA610(ctx, base);   // call original (or don't, to replace it)
       // post-logic
   }
   ```
2. **Mid-asm hook.**
   - Add a `[[midasm_hook]]` entry to `MarathonRecompLib/config/Marathon.toml.in` with `name`, `address` and `registers`.
   - Optional keys: `jump_address`, `jump_address_on_true`/`_on_false`, `return`/`return_on_true`/`_on_false`, and `after_instruction`.
   - Define `void NameMidAsmHook(PPCRegister& r3, ...)` anywhere in `MarathonRecomp/`. Return `bool` when the entry uses an `_on_true`/`_on_false` key.
   - Changing the TOML re-runs XenonRecomp.
3. **Replace a function with a host function:** `GUEST_FUNCTION_HOOK(sub_X, HostFunc);`, or `GUEST_FUNCTION_STUB(sub_X);` for a no-op. Arguments are marshalled automatically (`kernel/function.h`). Kernel imports and the D3D device functions use this.

**Guest memory:**
- `g_memory.Translate(guestAddr)` gives a host pointer, and `base + ctx.r3.u32` is the usual idiom inside hooks.
- Guest data is big-endian: use `be<T>` and `xpointer<T>`.
- Game types come from `api/Marathon.h`. Follow the conventions in `MarathonRecomp/api/README.md`:
  - `m_` members, and `p`/`sp`/`r` prefixes;
  - no enum classes;
  - `offsetof` asserts;
  - `MARATHON_INSERT_PADDING`.

## Renderer (gpu/)

**Split across files:**

| File | Contents |
|---|---|
| `video.cpp` | device creation, swapchain, `Present`, the render thread, the `ProcRenderCommand` overloads, and the D3D hooks |
| `guest_device.cpp` | device-level guest calls |
| `guest_shader.cpp` | guest shaders and their constant tables |
| `resources.cpp` | textures and buffers |
| `surface_variant.cpp` | EDRAM-aliased render target variants, with deferred clears |
| `pipeline*.cpp` | pipelines and precompilation |
| `render_resolution.cpp` | internal buffer sizes, from `Video::s_viewportWidth/Height` and `ResolutionScale` |

**Render commands.**
- Render commands are `std::variant` structs (`gpu/render_command.h`, namespace `RenderCommands`).
- The game thread enqueues them into `g_renderQueue`, and the render thread dispatches them to `ProcRenderCommand(const RenderCommands::X&)` through `std::visit`.
- The RHI is **plume** (`thirdparty/plume`): renderbag's `230c502` plus a few commits, on the `marathon-openxr` branch of the `iChris4/plume` fork:
  - `e431281` lets the game add Vulkan extensions (`VulkanAdditionalInstanceExtensions`, `VulkanAdditionalDeviceExtensions`), for OpenXR;
  - the next ones, from UnleashedRecompVR's plume, prepare single-pass stereo:
    - `RenderDeviceCapabilities::vertexShaderLayerAndViewport`;
    - `RenderTextureViewDimension::TEXTURE_2D_ARRAY`, an array view even of one layer, which Metal maps too;
    - `RenderGraphicsPipelineDesc::viewportCount`;
    - Vulkan framebuffers with every layer of their attachments, and clears that cover them;
    - whole-texture copies (Vulkan) and resolves (both APIs) over every layer both textures have.
  - Every texture desc must set `arraySize`: its default is 0, which copies and resolves nothing.

**Shader constants.**
- The guest writes them through `BeginShaderConstantF4` (`sub_825466E8`).
- At each draw they are flushed: `FlushRenderStateForMainThread` hands them to the render thread, which uploads them in `FlushRenderStateForRenderThread`.
- `SharedConstants` occupy c0 to c19: c17.y is `swappedBlendWeights` and c18 is `clipPlane`. In OpenXR builds, c20.x is single-pass stereo's eye mode and c21–c22 its clip planes per eye (see "Single-pass stereo"). New host shared constants must start at c23.

**Frame flow.**
- `DocMarathonState::Update` calls `Video::WaitOnSwapChain` before the game's update.
- `Video::Present`, on the game or loading thread, runs in this order:
  1. flush pending StretchRects;
  2. draw ImGui;
  3. `ExecuteCommandList`, which does the gamma pass into the swapchain image;
  4. wait on the swapchain, then present;
  5. wait on the frame fence;
  6. `CheckSwapChain`;
  7. a deferred `Video::Resize` (skipped while loading);
  8. `BeginCommandList`;
  9. the FPS limiter.
- The game always renders into the intermediary back buffer.
- Game logic is locked to 60 fps: `main.cpp` forces `Config::FPS = 60`.

**Adding a host shader.**
1. Create `gpu/shader/hlsl/<name>.hlsl`, with entry point `shaderMain`.
2. Add `compile_pixel_shader(name)` or `compile_vertex_shader(name)` to `MarathonRecomp/CMakeLists.txt`. On Apple, every compiled shader also needs a `.metal` file in `gpu/shader/msl`.
3. Create it with `CREATE_SHADER(name)` (`video_internal.h`). The generated `gpu/shader/shaders.h` includes every compiled header.
4. If it reads the texture heap or draws into the back buffer, it also needs a stereo variant for single-pass stereo:
   - write it with the macros of `gpu/shader/hlsl/vr_stereo.hlsli`;
   - add `compile_pixel_shader_stereo(name)` or `compile_vertex_shader_stereo(name)` under `if (MARATHON_RECOMP_OPENXR)`;
   - create it with `CREATE_SHADER_STEREO(name)`.

## Adding a user option

1. Declare it in `user/config_def.h`: `CONFIG_DEFINE(section, type, name, default, requiresRestart)`. The variants are `_HIDDEN`, `_LOCALISED`, `_ENUM` and `_ENUM_LOCALISED`.
2. **Enum options:** add the enum to `user/config.h` and its string mapping to `user/config.cpp`.
3. **Localised options:** add entries to `locale/config_locale.cpp` for all six languages: English, Japanese, German, French, Spanish, Italian.
4. **Menu:** to show the option there, edit `ui/options_menu.cpp`. In `OptionsMenuCategory`, `Debug` must stay last.
5. **Reacting to changes:** use the config callbacks, as in `VideoConfigValueChangedCallback`.

## Conventions

- **Formatting:** Allman braces, 4-space indent. New files are LF and UTF-8 without BOM. `core.autocrlf` is on, so files check out as CRLF; don't write a BOM. PowerShell 5.1 `Set-Content -Encoding utf8` adds a BOM, so edit files with the editor tools or Bash instead.
- **Line endings:** `MarathonRecomp/CMakeLists.txt` is stored CRLF in the index, unlike most files: keep it CRLF. Check a file's line endings with `git ls-files --eol`, not with Git Bash's grep.
- **Includes:** angle brackets, relative to `MarathonRecomp/`. Every runtime `.cpp` file gets `stdafx.h` as its precompiled header.
- **Logging:** `LOG*` macros from `os/logger.h`, using fmt syntax.
- **Generated files:** never edit `ppc/*`, `shader_cache.cpp`, `*.dxil.h`/`*.spirv.h`, or the BIN2C output under `res/`.

## VR (OpenXR)

The approach, the design notes and the phases are in the plan at `~/.claude/plans/i-d-like-to-make-giggly-wigderson-of-627a56ce-6e90-4e89-a14d-93f78412a1d1.md`. The Unleashed repo's CLAUDE.md, sections "VR (OpenXR)" and "Notes for VR work", records what was learned there.

### Enable
- Pass `--vr`, or set `[VR] VREnabled = true` in `config.toml`.
- The other `[VR]` keys, all in the options menu's VR tab (see "Comfort and options"):

  | Key | Meaning |
  |---|---|
  | `VRRenderScale` | Scale of the runtime's recommended eye size; applies at once |
  | `VRScreenDistance` | Distance of the floating screen, in metres |
  | `VRScreenWidth` | Width of the floating screen, in metres; it is 16:9 |
  | `VRWorldScale` | Game units per metre of head motion and eye distance, 100 by default (the game's units are centimetres). A larger value makes the world look smaller |
  | `VRCullingFieldOfView` | The vertical field of view, in whole degrees, that the game culls with in VR. Default 110; the game's own is 45 |
  | `VRHudDistance` | Distance of the HUD panel in front of the game camera, in metres. Default 1.5 |
  | `VRHudWidth` | Width of the HUD panel, in metres. Default 1.4; its height follows the game's 16:9 screen |
  | `VRLockRoll` | Level horizon: the eyes look out of the game camera without its roll. Default on |
  | `VRLockPitch` | The eyes look out of the game camera without its pitch (and roll); the player looks up and down with the head. Default off |
  | `VRCutsceneScreen` | Cutscenes go on the floating screen, as the game frames them, instead of around the player. Default on; movies and the main menu always do |
  | `VRSinglePass` | Single-pass stereo, after a restart: both eyes are drawn at once, each into its layer of the targets, instead of the right eye by replay. Default off; uses more video memory |

- Hidden keys, which `config.toml` only keeps if they are added by hand:

  | Key | Meaning |
  |---|---|
  | `VRDiagnostics` | Logs the camera markers and passes every 5 s. Writes `vr_shader_constants.txt` (every shader's constant table) to the user folder, and the whole log to `vr_log.txt` there (`os::logger::OpenFile`, flushed per line), to read after a headset session. The session before is kept as `vr_log.previous.txt`. On Windows the log is opened shared for deleting (`os::logger::OpenLogFile`), so that the game a restart starts can move it aside while the old one still writes |
  | `VRDebugEyeOffset` | Desktop stereo test, flat only: the world's main cameras swing sideways by this many game units, with a 4 s period, through the per-eye patch |
  | `VRDebugReplay` | Desktop replay test, flat only: each frame is drawn a second time over itself from its recording, as for the right eye. In frames with a world, the HUD is drawn apart as for the HUD panel and laid back over the picture (`CompositeVRHud`). The picture should look unchanged |
  | `VRDebugSinglePass` | Single-pass stereo's desktop test, flat only, after a restart: both eyes are drawn into their layers, and the window shows the right eye's. With `VRDebugEyeOffset`, only the right eye swings. The picture should look unchanged |
  | `VRPartialConstantUploads` | Off by default, after a restart: in VR and in the desktop tests of its renderer, the draws upload only the float constant registers their shaders declare. It saved no measurable time (see "Phase 4") |

- Without a runtime or headset, the game falls back to flat and logs why.
- **Restart:** an option that needs one (such as `VRSinglePass`) restarts the game from the options menu (`App::Restart`). In VR it passes `--vr` on, saves the config, and releases the headset before it starts the new game (`Video::ShutdownVR`: it waits for the GPU, then calls `VR::Shutdown`), so that the new game finds the headset free.

### Build
- The CMake option `MARATHON_RECOMP_OPENXR` is Windows-only, on by default, and requires `MARATHON_RECOMP_D3D12`. It defines `MARATHON_RECOMP_OPENXR`. Sessions run on D3D12 or Vulkan.
- The option is declared in the top-level `CMakeLists.txt`, so that `MarathonRecompLib` sees it. It builds XenosRecomp with `MARATHON_RECOMP_VR_STEREO`, which compiles every game shader a second time as its stereo variant (see "Single-pass stereo").
- It uses vcpkg's `openxr-loader` 1.1.60, linked statically.
- The `xr_*` host shaders are compiled only under the option, because they have no Metal versions.
- Builds without the option get inline no-op stubs from `xr/xr.h`.

### Code: `MarathonRecomp/xr/`, copied from UnleashedRecompVR and adapted
- **`core/`** is vendored verbatim from PrimedGun (`PortVr::OpenXRRuntime`, GPL-3.0-or-later). It is compiled without the PCH and with `MP_ENABLE_OPENXR`.
- **`xr.h/.cpp`** is the `VR` facade.
  - The session uses the graphics API the game picks: Vulkan under Wine or with `GraphicsAPI = Vulkan`, D3D12 otherwise. `VR::Init(vulkan)` chooses `XR_KHR_vulkan_enable` or `XR_KHR_D3D12_enable`.
  - With Vulkan, the OpenXR calls that may use the session's queue (session, swapchain and frame calls) take plume's lock on that queue (`LockGraphicsQueue`), under which plume submits and presents. D3D12 needs no lock.
  - A pacing thread always owns xrWaitFrame, xrBeginFrame and xrEndFrame. The game hands frames over in `VR::EndFrame`.
  - Game frames are scheduled 60 a second in headset cycles (`GetCyclesPerGameFrame`): 2 cycles per frame at 120 Hz, and alternately 1 and 2 at 90 Hz. Use 120 Hz.
- **`xr_d3d12.*`, `xr_vulkan.*` and `xr_input.*`** are unchanged from Unleashed (`xr_vulkan` as of its commit `ffcffd9`, without the foveation).
  - `xr_vulkan.cpp`: the graphics requirements; the runtime's instance and device extensions, handed to plume before it creates Vulkan (`XrVulkan::Prepare`); the physical device the runtime requires, as plume's preferred device; the session binding from plume's handles; the sRGB swapchain format; and the swapchain images wrapped as plume textures that do not own them, in `COLOR_WRITE`.
  - `xr_input.cpp` maps the controllers to an Xbox pad by physical position. The full layout is in `xr_input.h`.
  - It syncs them once per headset frame, in `VR::BeginFrame`.

### Input: `hid/`
- **`hid/peripheral/vr_gamepad.h`:** a `VRGamepad` peripheral, ID `HID_MAKE_PERIPHERAL_ID(3)`, type Gamepad, vendor Xbox.
  - Once the session exists, `Video::CreateHostDevice` calls `HID::AttachVRGamepad()`, which attaches it to user 0.
  - `PeripheralUser::GetState` merges it with any real pad. `SetVibration` rumbles the hands through `VR::SetRumble`.
  - Its input only counts while the headset has focus.
- **`PeripheralUser::IsFree`** ignores it, so a pad plugged in later still becomes player 1.
- **`PeripheralManagerSDL`** sets a player index on SDL pads only.
- **`HID::IsInputAllowed`** is also true while the headset has focus. In VR the window is usually not focused.
- **Recentre:** `HID::GetState` for user 0 passes "both thumbsticks held" to `VR::UpdateRecenterButtons`. Holding both on any of player 1's pads for a second recentres the view.

### Renderer hooks: `gpu/video.cpp`
Phase 1 keeps its output plumbing in `video.cpp`, because it is bound to that file's statics. Game-specific VR code from Phase 3 on goes into `gpu/video_vr.cpp`.

| Where | What it does in VR |
|---|---|
| `CreateHostDevice` | Calls `VR::Init` with the API the game picks, before creating the device, and creates the device of that API on the runtime's GPU (`VR::GetAdapterName`). If the device ends up on the other API (a fallback), VR is shut down and the game runs flat. Does not redirect Intel to Vulkan while VR uses D3D12. Calls `VR::CreateSession` on the direct queue. Creates the output pipeline (`xr_output_ps`, into `VR::GetImageFormat()`) and the mirror pipeline (`xr_blit_ps`). |
| `CheckSwapChain` | Turns window vsync off; the window size never triggers a resize. |
| `BeginCommandList` | Creates the intermediary even while the window is minimised. Creates `g_vrOutputTexture` at the eye image size. Its `ProcRenderCommand` starts recording the frame and snapshots the render state (see "Stereo"). |
| `WaitOnSwapChain` | Calls `VR::BeginFrame`. |
| `Present` | Calls `VR::BeginFrame` and `AcquireImages` before `ExecuteCommandList`, then `VR::EndFrame`. Skips the swapchain wait. The FPS limiter runs only when the headset did not pace the frame. |
| `ProcRenderCommand(ExecuteCommandList)` | `ExecuteVROutput`. For a flat frame: `CompositeVRHud` if the HUD was drawn apart, then `OutputVRImage` (gamma, stretch, copy into the screen image) → `MirrorVROutput` (window). For a stereo frame: the left eye's `OutputVRImage` and the mirror, with the HUD panel where the left eye sees it (see "HUD panel"), then the right eye's replay and its `OutputVRImage` (see "Stereo"), then the HUD panel's `OutputVRImage` into the screen image (see "HUD panel"). |
| `ComputeViewportDimensions` | Makes the game's screen 16:9, with the pixel count of one eye image. |

### Camera markers and diagnostics: `gpu/video_vr.cpp`
- **Markers** are hooks on the guest thread that renders, enqueued next to the draws:
  - `sub_82668928`, the world's draw job for one camera type (RenderWorld), is wrapped in `RenderCommands::VRBeginPass{cameraIndex, modeFlags, passFlags}` and `VREndPass`.
  - `sub_82590740`, `CameraImp`'s apply, copies the camera (view, projection, lens, clip plane) into a 1024-entry ring and enqueues `VRSetCamera{slot}`.
- **Shaders:** `CreateShader` in `guest_shader.cpp` parses each shader's constant table once into `GuestShader::vr` (`VRShaderInfo`, in `video.h`): the camera registers, whether it declares a sampler, whether it belongs to the 2D set, and the vertex shaders that place quads on the screen around a projected point (`lensflare`, `balloonicon`, `csd3D`).
- **Surfaces:** `resources.cpp` copies `g_surfaceCreationName` into `GuestBaseTexture::vrName`; the back buffer is named `backbuffer`.
- **Draws:** each draw calls `PrepareVRDraw` → `VROnDraw` while VR is active or a diagnostic key is set. A draw it patches uploads a patched copy of the vertex constants (`VRPatchVertexConstants`), and the next draw re-uploads its own.
- **Which camera a draw uses:** the one the render state holds, which is the last one applied, together with the camera type of the world pass it was applied in. Particles (`pe.fxo`, `AcrobataPrimitive.fxo`) are drawn into `framebuffer0` between world passes without applying a camera, through the last Main or MainXp.
- **The patch:** C = P⁻¹·E·P', with P the held camera's projection in row-vector form. Registers are rewritten as R'_k = Σ_i C[i][k]·R_i for `g_MatWVP`, `g_MatP` and `g_MatVP`. It applies to perspective, non-2D draws through a `main*` camera type or a reflection camera.
  - In stereo, E is the eye's transform from the camera's view space (`XrMatrixEyeFromView`, scaled by `VRWorldScale`). P' is P with the eye's frustum (`XrProjectionFrustumTerms`) in [0][0], [1][1], [2][0] and [2][1], keeping the game's depth terms.
  - For `VRDebugEyeOffset`, E is a sideways translation and P' = P.
  - **Reflection cameras** (`reflection0`, `reflectionsky`): C_r = S⁻¹·C·S, with S = P⁻¹·G·P and G the flip of the view's x axis (see "Reflections" in the engine notes). Each eye's reflection is the eye's camera mirrored.
  - **2D-set draws:** a draw counts as 2D by its vertex shader, or by its pixel shader when the vertex shader does not project through the camera. So `csd3D` draws (a `csd` pixel shader) are world draws.
  - **The clip plane** (shared constants, clip space) of a patched draw is uploaded as C⁻¹·q on a copy (`VRPatchClipPlane`), when enabled.
  - **Quads placed on the screen around a projected point** (`lensflare`, `balloonicon`, `csd3D`; see the engine notes): the patch moves the point. In stereo, their `DrawPrimitiveUP` vertices are also mapped on their upload copy (`TransformVRVertices`), so that their offsets from the point turn with the eye's roll and keep the size the game's field of view gives them: A = diag(P'00, P'11)·Rot(roll)·diag(1/P00, 1/P11) on the offset in normalised device coordinates (`SetVRVertexTransform`).
  - **The sun's glow** (and the visibility test's quad) is shaped as the sky around the sun looks from the eye instead (`SetVRSunVertexTransform`): the game's offset (x, y·W/H) is the direction s + x/P00·u + y·(W/H)/P11·v, with s the sun's direction, v the camera's up and u its right in the plane facing s, which the eye's projection maps projectively. The vertices get the linear part of that map at the sun: the shader draws with w = 1, so the texture is spread flat on the screen, and as a true trapezoid the glow's texture centre (on the quad's diagonal) left the sun towards the edges of the view, uncovering the test's black quad. A screen-sized quad, as the game draws it, shrank and squashed towards the edges of the headset's wide view.
  - **Lens flare:** its elements other than the glow at the sun (the third texture coordinate, at +0x24, is not 1) are skipped in stereo and with `VRDebugEyeOffset`: they are a camera's. Its draws are patched at infinity, E keeping only the eye's rotation: the glow places the sun 10 m away and the visibility test 1 km, and with the eye's translation the glow slid off the test's quad, which is drawn black. They are also skipped while the sun is outside the eye's view (its clip position through C, `IsVRSunInEyeView`), as the game loses them off its screen (the test's quad finds no pixel there): the game decides by its camera, and the shader divides by w itself, so with the sun behind the eye the glow was drawn mirrored, and with the sun square to the eye's direction the glow and the test's black quad grew over the whole view.
  - **The sky** (`mainsky`, `reflectionsky`) is patched at infinity too: the sky shaders centre the dome on the camera (`g_LightMisc(1)`), and with the head's translation its sun slid off the glow.
  - C is cached per camera applied, eye, offset and whether at infinity.
- **Logs (`VRDiagnostics`):**
  - every 5 s: draws, perspective draws and those outside the world passes (by shader, camera and target), the marker's P and V compared with c84 and c76, the cameras applied, and the player in the main camera's view;
  - each new frame structure, at most one every 5 s: the passes in order, with camera type, target, draw counts, checks and their first 3 post-processing pixel shaders;
  - every 5 s: the named render targets the draws through a camera read (by shaders, camera type and target), a sample of the lens flare and balloon icon draws (vertices and matrices), and the first reflection camera against the last main camera;
  - every 5 s: the textures a frame reads before it copies into them (`VROnTextureCopy`, called by `StretchRect`), with their readers, the frames since their last copy and whether the frame copies into them later; and the draws neither through a camera nor 2D (the post-processing), by shaders, camera type and target.
  - every 5 s: the frame timings, mean and max. The game thread's frame, its waits (for the headset, or flat the window; for the render thread's submission; for the GPU) and the rest. The render thread's span from the frame's start to its submission, its busy time, and of that the right eye's replay and the shader constant uploads (vertex and pixel, with their patches, and the kilobytes they write). The GPU's time on a frame's command list. `Video::Present` hands them over at its end (`VRNoteFrameTimings`).
  - every 5 s: single-pass stereo's layers, a dry run of `GetVRLayerCount`. Each surface the draws go into, with its name, size, format, samples and the layers it would get, its draws, those drawn per eye (through a main or reflection camera) and its passes. Each `StretchRect` copy, surface → texture. Flagged: per-eye draws into one layer, a render target and depth of different layers, and copies into fewer layers.
  - Only the samplers a pixel shader declares count as read (`VRShaderInfo::samplers`).
  - The post-processing logs label a shader with its file and the first 8 hex digits of its hash, as in `vr_shader_constants.txt`. A shader found in several `.fxo` files carries one of their names: the plain copy `62573AB4` is listed under `BurnoutBlurFilter.fxo`.
- `patches/debug_patches.cpp` (`Player::Object::Update`) feeds the player's position to the logs.

### Stereo: frame replay (`video.cpp`, `video_vr.cpp`)
- **Recording:** while VR is active, the render thread records each frame's commands before running them (`RecordVRCommand`). Running them draws the left eye.
  - Not recorded: `DestructResource`, `AddPipeline`, `BeginCommandList` and `ExecuteCommandList`.
  - `UnlockTextureRect` is replaced by `VRReplayUpload`, recorded as it runs: the same copy from the same upload memory.
  - Guest data pointers in the commands (constants, `DrawPrimitiveUP` vertices) stay valid until `Present` resets the intermediary allocator, after the frame has run.
- **Snapshot** at the end of `ProcRenderCommand(BeginCommandList)`: the render state (`VRFrameStartState`) and the surface variants' deferred clears (`SnapshotSurfaceVariantClears`).
- **Replay**, in `ExecuteVROutput`, when the left eye patched draws with the headset's views (`VRIsStereoFrame`) and both eye images were acquired:
  1. The left eye goes to its image and the window mirror.
  2. `RestoreVRFrameStart` puts the state back, sets every state dirty, and rebinds the pipeline layout and descriptor sets 0–4.
  3. `ReplayVRCommands` runs the recording, with `VRBeginReplay`/`VREndReplay` around it (eye 1; no statistics).
  4. The right eye goes to its image. The frame is submitted as a projection layer with the views it was drawn with.
- **Views:** latched at the frame's first patchable draw (`LatchVRViews`), and kept for both eyes and for the submission.
- **Flat frames** go to the floating screen: frames with no patched draw (menus, movies, loading), frames without views, split screen, cutscenes, movies and the main menu.
- **Cutscenes, movies and the main menu:**
  - `VRBeginGameFrame`, from `DocMarathonState::Update`, counts game frames, but not while paused.
  - `EventEntityTask::Update` (`sub_8264AC48`, a cutscene) calls `VRNoteCutscene` and `MovieObjectWmv::Draw` (`sub_8264CC90`) calls `VRNoteMovie`, both in `aspect_ratio_patches.cpp`. `MainMenuTask::Update` (`sub_824FFCF8`, `MainMenuTask_patches.cpp`) calls `VRNoteMainMenu`. Each records the game frame.
  - The world job's hook says in `VRBeginPass` whether any happened in the last 2 game frames; a cutscene counts only with `VRCutsceneScreen`.
  - The frame's first world pass latches that (`g_vrSceneFrame`). The frame then patches nothing, draws its HUD in the frame, and goes on the floating screen. The changes are logged (`[VR] A cutscene plays`, `A movie plays`, `The main menu shows`, `The cutscene, movie or main menu is over`).
  - The title screen's background is a movie (`sound\title_loop_GBn.wmv`, its music too). Its frames have world passes without draws through a camera, so they were flat already.
  - The main menu's screens that show characters (episode and trial select, multiplayer) draw them through a `main` camera (`Unknown`), in front of a 2D background drawn in the same `main` world passes, and the menu into the back buffer. Per eye, the background filled the whole view, the menu went on the HUD panel, and the window showed no menu. Its other screens have no draw through a camera, so they were flat already.
- **Split screen:** a frame that applies two different main camera objects in `main` world passes stops patching and is drawn flat. So are the next 60 frames after the last one that does. Both changes are logged.
- **Culling:** `sub_82590938` (`CameraImp`'s culling frustum) is wrapped to set a flag. In VR, `CameraImp_SetFOV` then raises the culling field of view to `VRCullingFieldOfView`; the projection keeps the game's 45°.
- **Radial blur** is off in VR (`DisableRadialBlur`). It is `BurnoutBlurFilter`, whose shaders upstream's `RadialBlur` option replaces when set to Enhanced.
- **Effects across frames and post-processing.** Checked with `VRDiagnostics` in a headset session through Wave Ocean A and B, Soleanna and Aquatic Base. None needs a change:
  - No frame reads a texture and then copies into it, so no effect carries a picture into the next frame: there is no luminance adaptation and no feedback. The textures read before the frame copies into them are stale ones the game stops refreshing, the same for both eyes:
    - `reflection0` in Aquatic Base, read by `Water03`, copied into hundreds to thousands of frames earlier;
    - `csm` on the menus that show the characters, which have no shadow passes.
  - The post-processing runs within the frame on its own picture, so each eye's replay runs it again:
    1. `rt_restoration` into `framebuffer_hdr`;
    2. a copy into `framebuffer0`;
    3. bloom's chain (`framebuffer_1_4_0`…`framebuffer_1_32_1`, `BloomFilter`);
    4. the copy into the back buffer.
  - `DepthOfFieldFilter` and `MotionBlurFilter` are loaded at start-up but never drew, and no render script names them.
  - `RenderAction::Capture` (the HDR copy, OpticalCamouflage's `capture0`) is a `StretchRect` within the frame, replayed per eye.
  - `pe.fxo`'s `c_UserView` (c210–c221, in `pe_2_01`) brings the particle into the camera's view space; it is then projected through `g_MatP`, which is patched.
  - `MefiressSpecific`'s `c_mTexViewProj` projects `user_texture` onto the world by position. The `user0` pass of `render_firstmefiress` draws that texture, through a camera that is not patched. The matrix and the texture come from the same camera, so the lookup is the same in both eyes. Not yet seen at the boss.
- **Known for later:**
  - The shadow passes are drawn again for the right eye, with the same result: GPU time only.
  - A dynamic vertex buffer rewritten within a frame would show its last contents in the right eye.
- **Desktop check:** `VRDebugReplay` exercises restore and replay without a headset.

### HUD panel (`video.cpp`, `video_vr.cpp`, `xr.cpp`)
- **What goes on it:** in a frame that may be replayed (`VRBeginRenderFrame(stereo, hudPanel)`), once the eye's pass has drawn the world (`g_vrEyeWorldDraws`, perspective draws through a `main*` camera), `VROnDraw` routes each draw into the back buffer (`VRDrawRoute`):
  - `Hud`: the 2D shader set (`csd`, `csdBG`, `font`, `gindows`, and `MaskCopyFilter` for the radar map), drawn into `g_vrHudSurface` instead, in the left eye's pass only; `Skip` in the replay.
  - `DrawAndHud`: a fade (one untextured quad, 12-byte CSD `DrawNoTex` vertices or a pixel shader without samplers, covering the whole back buffer) or any other non-world draw into the back buffer after the HUD. It is drawn as made, in each eye, and in the left eye's pass its destination blend factor is also applied to the HUD texture (`BeginVRHudDraw(true)`), so a fade fades the HUD drawn before it.
  - 2D drawn before the world, and world draws, stay in the eyes. The balloon icons (`balloonicon.fxo`) and the enemies' gauges (`csd3D.fxo`) are drawn under `mainafterpp` into `framebuffer0`, before the HUD.
  - ImGui (`VROnImGui`) goes into the HUD texture the same way, with `g_imHudAdditivePipeline` for additive drawing.
- **The HUD texture** (`g_vrHudSurface`, `vrhud`) is a host `GuestSurface` with the back buffer's size and format, made in VR and for `VRDebugReplay` (`UpdateVRHudSurface`). It is cleared to 0 at the frame's first HUD draw (`ClearVRHud`) and holds colours premultiplied by their coverage: `BeginVRHudDraw` keeps the game's colour blend, sets the alpha blend to (ONE, the colour's destination factor), or (ZERO, ONE) for additive draws, and forces alpha writes. `EndVRHudDraw` restores the render target and blend.
- **Output:** in an immersive frame, `OutputVRImage(screen, true)` stretches it into the screen swapchain's image through `xr_hud_ps` (gamma like the eyes, then premultiplied again in linear light, since the image is read as sRGB). `VRFrameResult::hud` makes `VR::EndFrame` add a quad layer over the projection layer (`XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT`), at `VRHudDistance` in front of the recentred head position and heading (the game camera), `VRHudWidth` wide. `[VR] HUD panel shown/hidden` is logged on change.
- **Flat frames** that drew their HUD apart (no views, or the eye images missing) lay it back over the back buffer first (`CompositeVRHud`, `copy_color_ps` with a premultiplied blend).
- **The window** shows the left eye with the HUD panel where that eye sees it (`MirrorVROutput(&views.eyes[0])`, `xr_blit_ps`):
  - The panel is placed as `VR::EndFrame` places it: in the recentred head's space (the views' space), `VRHudDistance` straight ahead at head height, `VRHudWidth` wide in the game screen's shape. Its centre and half axes go into the left eye's space (the inverse of the eye's orientation, `RotateByInverseQuaternion`).
  - Each window pixel's ray through the eye (the tangents of the eye's field of view across the picture) meets the panel's plane, which gives its HUD texture coordinate.
  - The HUD is box-filtered over the pixel's footprint (up to 4×4 bilinear samples), since it shrinks into the window, and blended as the game would blend it over the picture before its gamma correction: pow(pow(picture, 1/γ)·(1 − a) + hud, γ).
- **Logs (`VRDiagnostics`):** every 5 s, frames with a HUD, draws on the panel, ImGui frames, fades, other draws covering the panel (by shader) and 2D left in the eyes; the largest untextured 2D draw with its bounds and `g_RTDimensions`, to check the fade test. The frame structure counts HUD and covering draws per pass.
- **In Soleanna** (desktop test): 16–23 HUD draws a frame into `backbuffer` after `mainafterpp`; no fades, no other draws after the HUD; 60 fps with replay.

### Comfort and options (`video_vr.cpp`, `video.cpp`, `ui/options_menu.cpp`)
- **Horizon lock:** in stereo, E goes through L first (E' = L·E, `GetVRHorizonLock`), L being the rotation of the camera's view space that levels it: without its roll (`VRLockRoll`), or without its pitch and roll, keeping its heading (`VRLockPitch`). The world's up is +y (the water's plane is (0, 1, 0) in world space). L is the identity when the camera looks straight up or down.
  - Each camera is levelled by its own view; a reflection camera by the main camera's (`g_vrLevelView`, the last one a `main` pass applied, kept at the frame's start for the replay), since an eye's reflection is its levelled camera mirrored.
  - The quads placed around a projected point turn by the levelled camera's up, so they stand upright in the levelled world.
  - The HUD panel and the floating screen are placed in the headset's space, so the lock does not move them.
- **Live render scale:** `VideoConfigValueChangedCallback` passes a new `VRRenderScale` to `VR::SetRenderScale`. `Video::Present`, after the frame fence, waits for the GPU and calls `VR::ApplyRenderScale`, which replaces the three swapchains under `xr.cpp`'s lock and drops the retained layer. The game's screen follows: `ComputeViewportDimensions` and a deferred `Resize`.
- **Options menu:**
  - `OptionsMenuCategory::VR` comes before `Debug`. It is shown only in builds with `MARATHON_RECOMP_OPENXR`.
  - The category cursor moves over the visible categories (`IsCategoryVisible`).
  - Distances and sizes are shown in metres, the culling field of view in degrees, and the world scale as a percentage of 100 units per metre (step 1).
  - Float sliders are kept on their steps (0.01, or 1 for the world scale), so they are saved as shown.
  - The strings are in `locale/config_locale.cpp` and `locale/locale.cpp` (`Options_Category_VR`, `Options_Desc_Category_VR`), in all six languages.
- **Not changed:**
  - The townsfolk spawn cone (`CTownsKeeper_*`). A spawn point must pass `sub_8251DD00`, which is true inside a cone ahead of the camera (`sub_82689DC8(point, camera position, direction, angle, distance)`; 40° and 100 m by upstream's comment), and `sub_8251E358`, a Kaim query from the camera's position. Widening the cone would only spawn townsfolk in a wider area. Whether the headset's wider view shows them appear is still to check in Soleanna.
  - No HUD marker projected on the CPU has been found in this game: the world markers (`balloonicon`, `csd3D`, `lensflare`) are placed by their vertex shaders.

### Test setup
- **Headsets:**
  - Quest 3 through Virtual Desktop, which has its own OpenXR runtime. Phase 1 was confirmed on this one.
  - PS VR2 on SteamVR. The Sense controllers show up as `oculus/touch_controller`.
- **Refresh rate:** use 120 Hz on either headset, so each 60 fps game frame is shown exactly twice. Quest 3 at 72 Hz cannot pace 60 fps evenly.
- **Running a test:** start it from a terminal:
  1. `cd C:\Users\Christophe\Documents\MarathonRecomp-Windows-x64`
  2. `<repo>\out\build\x64-Clang-RelWithDebInfo\MarathonRecomp\MarathonRecomp.exe --use-cwd --vr`
- **Never copy the exe into the install.**
- If a build fails to link because a test session left `MarathonRecomp.exe` running, closing that process is allowed.

### Status
**Phase 1** is committed and confirmed in the headset: the floating screen on D3D12, tested on Quest 3 through Virtual Desktop.

**Phase 2** is committed and confirmed in the headset: the motion controllers as player 1's pad, with rumble and recentring.

**Phase 3** is committed and confirmed in the user's desktop stereo test: camera markers, shader and surface tags, diagnostics, and the fake eye offset.
- With `VRDebugEyeOffset`, the level, Sonic, enemies, water, sky and particles all sway together.
- The marker's P and V equal c84 and c76 exactly.
- The particles are the only perspective draws outside world passes. They are patched through the held camera.
- A few hundred perspective draws in some 5 s periods were not patched (camera type not `main*`, or 2D): still to identify.

**Phase 4** is committed and confirmed in the headset: stereo with head tracking, by frame replay.
- It builds with the option on and off.
- With `VRDebugReplay`, the title screen drawn twice per frame looks unchanged and holds 60 fps.

**Phase 5, first part** (the HUD panel: CSD HUD, fades and ImGui) is committed and confirmed in the headset.
- It builds with the option on and off.
- With `VRDebugReplay` in Soleanna, the HUD, the pause menu and the options menu drawn apart and laid back look unchanged, at 60 fps.
- In the headset: the HUD, the pause and options menus, hints, subtitles and the results screen are on the panel, sharp, at a comfortable distance and size.

**Phase 5, second part** (what the headset test found still following the head) is committed and confirmed in the headset:
- the enemies' gauges (`csd3D.fxo`, which counted as 2D and was not patched) and the balloon icons over people's heads (`balloonicon.fxo`: placed right, but upright on the screen) stay put;
- the water's reflections (the reflection passes, drawn from the game camera) are each eye's;
- the radar map is on the panel (`MaskCopyFilter`);
- the sky is at infinity; the sun's glow stays centred on the sun, keeps its angle and faces the player, without the visibility test's black quad, and is hidden while the sun is outside the eye's view;
- it builds with the option on and off, and the flat title screen is unchanged.

**Phase 5, third part** (cutscenes and movies on the floating screen) is committed and confirmed in the headset:
- the logos, the title screen and the pre-rendered cutscenes (`e0000`) are movies, and stay flat;
- cutscenes drawn in 3D by the engine go on the floating screen, and the world returns to stereo with the HUD panel when the player gets control;
- it builds with the option on and off, and the flat title screen is unchanged.

**Phase 5, leftovers** (the other per-eye effects) are settled, without a change to the picture. See "Effects across frames and post-processing":
- the diagnostics for textures from earlier frames and for the post-processing are committed;
- a headset session in Wave Ocean A and B, Soleanna and Aquatic Base found no effect that needs a change, and held 60 fps per eye with `VRDiagnostics` on;
- it builds with the option on and off, and the flat title screen is unchanged;
- still to see: `MefiressSpecific` at the first Mephiles boss.

**Phase 6** (comfort settings and the options tab) is committed and confirmed in the headset:
- the VR tab in the options menu and its settings, including the horizon lock (`VRLockRoll`, `VRLockPitch`);
- 60 fps held in Soleanna and its town missions;
- the headset resolution changes live (`[VR] Rendering at 1208x1014 per eye (scale 0.30)`, then 5034x4224 at 1.25), with 3–5 headset frames without a picture at each change;
- it builds with the option on and off, and the flat title screen is unchanged.

**Phase 7** (Vulkan) is committed and confirmed in the headset:
- the session on Vulkan with `GraphicsAPI = Vulkan`, on SteamVR with the PS VR2 at 90 Hz (`[VR] Session created on 'SteamVR/OpenXR : lighthouse' (SteamVR/OpenXR, Vulkan)`), with sRGB swapchain images (`B8G8R8A8_SRGB`);
- the title screen's movies on the floating screen, White Acropolis per eye with the HUD panel, at 60 fps (300 new frames per 5 s, out of 451 headset frames);
- it builds with the option on and off, and the flat title screen is unchanged on D3D12 and on Vulkan.

Phases 1 to 7 are done. The mask of the area the lenses hide and foveation get a plan of their own.

### Single-pass stereo
The plan is at `~/.claude/plans/humble-frolicking-chipmunk-of-1f05c1e0-62b9-4440-8ed2-196608216769.md`. In short:
- every shader gets a stereo variant;
- targets get one layer per eye;
- one draw covers both eyes;
- the `VRSinglePass` option is in the VR tab, off by default, and replay stays as the fallback.

Its five phases are done. Single-pass draws the same picture as replay, at 60 fps on both APIs. It saves about 0.4 ms of the render thread per frame, but no GPU time, so it stays off by default (see Phase 4).

Its phases:
- **Phase 0:** timings and a layer dry run, in the `VRDiagnostics` log.
- **Phase 1:** plume's layered rendering.
- **Phase 2:** the stereo shader variants.
- **Phase 3:** the layered renderer and the option.
- **Phase 4:** measurements and optimisations.

**Layer rule** (`GetVRLayerCount`, `video_vr.cpp`):
- **1 layer:**
  - textures the game only reads, texture arrays and volumes (the shadow cascades are drawn into the slices of the `csm` array);
  - the names `csm*`, `radermap*` and `user*`;
  - square targets, and targets of 64 px or less.
- **2 layers:** every other surface, and every texture made to be drawn or copied into (`GuestBaseTexture::vrTarget`, set by `VRTagResource`).

**Phase 0** is committed. It builds with the option on and off, and the flat title screen is unchanged. It was checked in a headset session on SteamVR with the PS VR2 (Vulkan, 4916×2766 eye images), through Wave Ocean A and B, Aquatic Base A and B, Kingdom Valley A–D and Soleanna.

**The replay baseline**, averaged over the 361 blocks of 5 s drawn per eye:
- the game thread: 16.7 ms frames (60 fps everywhere), of which 10.6 ms waiting for the headset and about 4 ms working (Soleanna 6.9);
- the render thread: busy 2.4 ms a frame, of which the right eye's replay 0.7 ms (Soleanna 4.7 and 1.4);
- the GPU: 7.8 ms a frame for both eyes (Kingdom Valley about 10, peaks near 14).

Nothing is the limit: the headset paces the game.

**What the layer log found:** the rule holds.
- The world passes (`main`, `mainpsi`, `mainsky`) draw into the unnamed MSAA HDR surface and its depth.
- The reflection passes draw into `reflection0` and `depthstencil_1_4`.
- The `mainxp`, `mainoc`, `mainglare` and `mainafterpp` passes draw into `framebuffer0`.
- All of these get 2 layers.
- `light0`–`light3` draw into the slices of the `csm` array, 8192², which keeps 1 layer.
- The bloom chain and the back buffer are drawn outside the passes.
- Every copy keeps its layers.

The only flag is a harmless one. The orthographic `radermap` pass draws the radar into the MSAA HDR surface, which is copied into the 983×983 `radermap` texture (1 layer). Both layers would hold the same radar, so copying layer 0 loses nothing.

**Phase 1** (plume's layered rendering, the commits above) is committed and confirmed in the headset:
- `[VR] Vertex shaders can/cannot choose the render target layer and viewport` is logged at device creation, in VR or with `VRDiagnostics`. Both APIs can on this machine's GPU;
- it builds with the option on and off, and the flat menus look unchanged on D3D12 and on Vulkan, at 60 fps.

**Phase 2** (the stereo shader variants) is committed and confirmed in the headset.

- **XenosRecomp:**
  - it comes from `iChris4/XenosRecomp`, branch `marathon-vr-single-pass`, on sonicnext-dev's `e49dd44`;
  - built with `MARATHON_RECOMP_VR_STEREO`, it recompiles each shader a second time with `stereo = true` (`#define VR_STEREO`), into DXIL and SPIR-V caches of their own (`g_compressedStereoDxilCache`, `g_compressedStereoSpirvCache`). There is no Metal variant;
  - each `ShaderCacheEntry` gains `stereoDxilOffset/Size` and `stereoSpirvOffset/Size`, which are 0 without it;
  - its single-file mode takes `--stereo` as a 4th argument.
- **What the stereo variant changes** (`shader_common.h`, `shader_recompiler.cpp`):
  - **The eye** is computed first: from `SV_InstanceID` in the vertex shader (`VR_STEREO_EYE`), and passed to the pixel shader as `nointerpolation uint EYE`.
  - **Layer and viewport:** the vertex shader also writes `SV_RenderTargetArrayIndex` and `SV_ViewportArrayIndex`: the eye on a layered target, else 0.
  - **Signature:** the position, the eye, the layer and the viewport, then the interpolators. The pixel shader declares the layer and the viewport too on D3D12 (not on SPIR-V), so that the registers match.
  - **Constants:** vertex constants come in two blocks of 256 registers, eye 0's then eye 1's (`g_vrConstantBlock`). Pixel constants stay one block.
  - **Per-eye slots:** the clip distance uses the eye's plane. The conditional survey and conditional rendering use the eye's slot, `index + eye·64`.
  - **Textures:** 2D textures are read as `Texture2DArray`, at layer `eye`. The layer is clamped, so a texture of one layer gives its own.
- **Eye mode:** `g_VREyeMode`, at c20.x. Its bits are those of Unleashed:

  | Bits | Meaning |
  |---|---|
  | `VR_STEREO_EYE_MODE_MASK` = 3 | 0 or 1 forces an eye; 2 (`PARITY`) takes it from the instance's parity |
  | `VR_STEREO_LAYERED` = 4 | the target has a layer per eye |
  | `VR_STEREO_SHARED_VERTEX_CONSTANTS` = 16 | both eyes read the first vertex block |

- **Clip planes:** one per eye, at c21–c22 (`SharedConstants::vrClipPlanes`): `clipPlane`, through the eye's patch when the draw is patched (see Phase 3).
- **Host shaders:**
  - `gpu/shader/hlsl/vr_stereo.hlsli` holds the macros: array textures, the layer outputs, the eye inputs, and a source layer clamped to the texture's.
  - Each host shader except `enhanced_burnout_blur_*` gets a `.stereo` variant (`compile_*_shader_stereo`, compiled with `-DVR_STEREO`). `CREATE_SHADER_STEREO` picks it when `g_vrSinglePass` is set.
  - While single-pass is on, the radial blur is off and its enhanced replacement unused.
- **Loading:**
  - `g_vrSinglePass` is decided in `CreateHostDevice`, before `LoadEmbeddedResources`, which then decompresses the stereo cache. `GetOrLinkShader` reads the stereo offsets.
  - It needs `vertexShaderLayerAndViewport` and a stereo cache.
  - `VRSinglePass` sets it in the headset and `VRDebugSinglePass` flat (see Phase 3).
- **Views:** while single-pass is on, every 2D shader view is an array view (`GetShaderViewDimension`, `video.h`). That covers:
  - game textures and surfaces, and surface variants;
  - DDS and stb textures, and the ImGui font;
  - the null descriptors;
  - the intermediary, the HUD texture and the eye output (`SetHostTextureDescriptor`).

  `GuestBaseTexture::viewDimension` keeps the logical dimension, for binding and framebuffers.
- **Cost:** OpenXR builds compile all 914 game shaders twice. The stereo caches are 1.2 MB (DXIL) and 1.0 MB (SPIR-V) compressed, about as much as the plain ones.
- **Checks:**
  - it builds with the option on and off;
  - the flat title screen is unchanged on D3D12 and on Vulkan, with and without `VRDebugSinglePass`, at 60 fps;
  - in the headset, with `VRDebugSinglePass` over replay, the stages look unchanged on D3D12 and on Vulkan, drawn per eye at 60 fps.

**Phase 3** (the layered renderer and the option) is committed and confirmed in the headset, on D3D12 and on Vulkan, together with the restart from the options menu.

- **Activation:** `CreateHostDevice` turns single-pass on with `VRSinglePass` in the headset, or `VRDebugSinglePass` flat, when the GPU can choose the layer and the build has stereo shaders. It logs `[VR] Single-pass stereo on: both eyes are drawn at once.`, or why it stays off (replay then draws the right eye).
- **Layers:** `GuestBaseTexture::layerCount`, from `GetVRLayerCount`:
  - surfaces (`CreateSurface`; surface variants are also keyed by it);
  - textures made to be drawn or copied into (`CreateTexture`, after `VRTagResource`).

  The intermediary back buffer has 2 layers; the HUD texture and the eye output 1.
- **Viewports:** every pipeline has two (`GetVRViewportCount`): the game's (`pipeline.cpp`) and the host's (`CreateHostPipeline`). `SetHostViewport` and `SetHostScissor` set two identical rects.
- **Draws** (`DrawForVREyes`, `GetVRStereoDraw`, `video.cpp`):

  | Kind | When | How |
  |---|---|---|
  | `BothEyes` | most draws | 2 instances, eye mode `PARITY \| LAYERED` |
  | `EachEye` | the eyes differ in their vertices or in whether they draw (`VRDrawDecision::eachEye`) | once per eye drawn, the eye forced; a `DrawPrimitiveUP` gets each eye's vertices on a copy (`TransformVRVertices`) |
  | `LeftEye` | a target of 1 layer (the HUD texture, `csm`, `radermap`…), or a render target and depth of different layers | eye 0 into layer 0 |

- **Per-eye patch:** `VROnDraw` decides for each eye a draw reaches (`VRDrawDecision::eyes`), each patch in its own cache slot (`g_vrPatches`, `UpdateVRPatch`). In the replay, `eyes[0]` is the pass's eye.
  - A patched draw uploads two blocks of vertex constants, each through its eye's patch; an unpatched one uploads one block, with `SHARED_VERTEX_CONSTANTS`.
  - Each eye's clip plane goes to c21–c22, through its patch.
  - The lens flare's elements, and its glow while the sun is outside an eye's view, are skipped per eye. Each eye's visibility test writes its own survey slot: the buffer is doubled, and `SetConditionalSurvey` clears both slots.
- **Copies:**
  - shader copies and resolves draw an instance per layer of the destination, reading the source's same layer or its last;
  - a texture with more layers than its surface is copied by shader; hardware resolves cover the layers both have;
  - a surface of 2 layers is not redirected into an array's slice (`CanRenderToSlice`);
  - `UnlockTextureRect` writes every layer.
- **Host draws:** ImGui into the back buffer and `CompositeVRHud` draw an instance per layer. ImGui on the HUD panel and the outputs draw one.
- **Output:** nothing is recorded. An immersive frame outputs layer 0 to the left eye and the mirror, then layer 1 to the right eye (`xr_output_ps`'s `g_Layer`). Flat frames show layer 0. The desktop gamma pass shows the last layer (`gamma_correction_ps`'s `g_Layer`), so `VRDebugSinglePass` shows the right eye's.
- **Logs (`VRDiagnostics`):** every 5 s, the draws for both eyes at once, once per eye, and for the left eye only, and those into a render target and depth of different layers.
- **Checks so far:**
  - it builds with the option on and off, and the flat title screen is unchanged on D3D12 and on Vulkan;
  - with `VRDebugSinglePass`, the flat title screen looks unchanged on D3D12 and on Vulkan, in the right eye's layer, at 60 fps. All its 2,700 draws per 5 s are made for both eyes at once, none into layers that differ;
  - `VRDebugReplay` looks unchanged, alone and with `VRDebugSinglePass` (the HUD drawn apart and laid back over both layers);
  - the eye offset test needs a stage: the title screen's background is a movie.
- **The headset session** on Vulkan, logged on SteamVR with the PS VR2 at 4916×2766 per eye, through Soleanna, Wave Ocean, White Acropolis, Kingdom Valley and Aquatic Base:
  - 60 fps everywhere, 300 frames per eye per 5 s;
  - no draw into a render target and depth of different layers;
  - for the left eye only: the shadow passes into `csm` and the HUD panel, about 200,000 draws per 5 s. Once per eye: the balloon icons, the enemies' gauges and the sun's glow, up to 1,300 per 5 s;
  - against the replay baseline: the render thread busy 2.1 ms a frame (2.4), the GPU 6.4 ms (7.8), Kingdom Valley 7.1 ms with peaks at 10.7 (about 10, peaks near 14). The stages differ from Phase 0's session, so Phase 4 compares both modes in the same places;
  - the restart from the options menu, after turning `VRSinglePass` on, hung (Windows logged an application hang). It started the new game without `--vr`, while the old one still held its session. Fixed, see "Restart" under "Enable": the game now comes back in the headset, on D3D12 and on Vulkan.
- **On D3D12** (SteamVR, PS VR2), Soleanna and Wave Ocean: 60 fps, no draw into layers that differ, the GPU about 4.5 ms a frame.

**Phase 4** (measurements and optimisations) is measured in the headset. Single-pass stereo and partial constant uploads both stay off by default: neither is clearly faster.

- **The comparison**, on D3D12 (SteamVR, PS VR2, 4916×2766 per eye) in Radical Train A and B, the same stages for the three sessions, at 60 fps throughout. Means per frame:

  | | Replay (partial uploads) | Single-pass (partial uploads) | Single-pass (full uploads) |
  |---|---|---|---|
  | Render thread busy | 2.56 ms, of which replay 0.59 | 2.17 ms | 2.07 ms |
  | Constant uploads | 0.32 ms, 689 KB | 0.27 ms, 539 KB | 0.30 ms, 6,397 KB |
  | Game thread waiting for the render thread | 1.42 ms | 1.00 ms | 0.94 ms |
  | GPU | 4.69 ms | 4.73 ms | 4.72 ms |

  - Single-pass saves about 0.4 ms of the render thread and of the game thread's wait for it. The GPU time is the same. The Vulkan sessions of Phases 0 and 3 (7.8 ms against 6.4) were in different stages.
  - Partial uploads write 12 times fewer bytes but save about 0.03 ms: what an upload costs is the draw's overhead and the patch, not the bytes.
- **Partial constant uploads** (`VRPartialConstantUploads`, hidden, off by default), as in Unleashed's `2333a44`:
  - `VRParseShaderConstants` records the float registers each game shader's constant table declares (`VRShaderInfo::constantMask`). XenosRecomp reads constants only by their names and writes the literal ones into the code, so these are the only registers read. A table that ends early, a shader without one, and the host's shaders keep every register.
  - In VR and in the desktop tests of its renderer (`VRDebugSinglePass`, `VRDebugReplay`), a draw copies, patches and uploads only those registers (`CopyShaderConstants`). The others are left as they are in upload memory. A shader that reads registers the last upload lacks gets a new upload (`g_vrUploadedVertexConstants`, `g_vrUploadedPixelConstants`).
  - The camera patch reads the game's constants and writes the copy (`VRPatchVertexConstants(original, constants, eye)`), since a shader may declare only the first registers of a matrix.
  - XenosRecomp bounds a relative read of an array by the end of the register file, not by the array's declared size. A shader that read past its array would read registers that were not uploaded. None is known; Unleashed found none either.
  - Flat play is unchanged: it uploads every register, as before.
  - Played with it in Radical Train, in replay and in single-pass, on D3D12; no problem was reported.
- **Timings:** the 5 s log's timings add the constant uploads' time and kilobytes per frame.
- **Not done:** drawing frames known to be flat (cutscenes, movies) for the left eye only. Only those frames' GPU time would drop, nothing limits the frame rate, and the right eye's layers would go stale for the frames after them, unless every copy in those frames also filled both layers.
- **Checks:**
  - it builds with the option on and off;
  - flat, with `VRDebugSinglePass` and with `VRDebugReplay`, the title screen's movie and the options menu draw correctly, at 60 fps;
  - on the title screen the constant uploads drop from 15 KB a frame to under 1 KB with partial uploads.

### Workflow
Each phase ends with these steps:
1. a clean build, also with `-DMARATHON_RECOMP_OPENXR=OFF`;
2. a flat regression run;
3. a headset test by the user;
4. a commit with no attribution lines;
5. a push to `origin` once the user confirms the phase in the headset.

Submodule commits go to their forks first.

### Engine notes for VR
The register table comes from an offline read of the shader archives; the rest from the recompiled code.

**Vertex shader camera registers**, the same in every shader:

| Constant | Register |
|---|---|
| `g_MatW` | c64 |
| `g_MatWV` | c68 |
| `g_MatWVP` | c72 |
| `g_MatV` | c76 |
| `g_MatVI` | c80 |
| `g_MatP` | c84 |
| `g_MatVP` | c88 |
| `g_mtxCSMViewProj` | c92 |
| `g_BoneMtx` | c96–c191 |

- Matrices are stored by column: register k is clip component k.
- Pixel shaders have no camera matrices.
- **Camera passes** are named after their camera: `main*` (world), `light*` (shadows), `reflection*`, `rader*` (radar map) and `user*`.
- **HUD and 2D shaders** are identified by filename: `csd`, `csdBG`, `font`, `gindows`, and `MaskCopyFilter` (`HUDPopupScreen`'s picture through its mask: the radar map, drawn into the `radermap` texture by the orthographic `radermap` passes).
- **Reading a shader:** `tools/XenosRecomp`'s single-file mode translates one shader to HLSL: `XenosRecomp <shader> <out.hlsl> tools/XenosRecomp/XenosRecomp/shader_common.h`. The `.fxo` files in `out/build/<preset>/MarathonRecompLib/shader/xenon/shader/` hold several shaders each: split them at each container (the big-endian flags word & 0xFFFFFF00 == 0x102A1100; its size is the sum of the words at +4 and +8).

**Quads placed on the screen around a projected point.** Their vertex shaders project one point and offset the vertices from it in normalised device coordinates, with w = 1:
- `balloonicon.fxo` (`CObjBalloonIconDrawable`, the icons over people's heads): the point is W's origin through `g_MatWVP`; the offset is (15·x, 30·y) / clamp(w, 200, 2000).
- `csd3D.fxo` (CSD scenes in the world: `enemy_powergage`, flagged `CSD_3D`): the point is W's origin; the offset is (2x/W − 1, 1 − 2y/H)·500/w, with x and y the CSD's pixels and W and H from `g_RTDimensions`.
- `lensflare.fxo`: the sun's direction is `g_MatW`'s translation, through `g_MatV`'s rotation and `g_MatP`. Each element is a `DrawPrimitiveUP` of 6 vertices (`SoX::Graphics::Vertex`, 0x3C bytes), at k·(the sun's point) + (x, y·W/H), k being the third texture coordinate (+0x24: 1 for the glow, then 0.9, 0.8, 0.6, 0.4, −0.4 and −0.6). The sun is placed at 1000 units in its direction for the elements (vertex shader 0), 100000 for the visibility test (vertex shader 1). `mainxp` draws the test: a quad of ±0.0156 under a conditional survey (`conditional_survey_ps`, which writes (0, 0, 0, 0)); `mainglare` draws the 7 elements under conditional rendering.

**Reflections** (`render_reflection.lua`): stages with `ReflectionAreas` (an `rfzone` file) draw a `reflection0` pass (camera Reflection0) and a `reflectionsky` pass (ReflectionSky) into the `reflection0` texture, A8R8G8B8 at the back buffer's size, while the camera is in one of the areas. The water shaders (`Aqua00`, `Water03`, `TpjWater00`…) read it as `g_smpDynamicEnvMap` (s10) at their pixel's screen position, flipped in x, plus the normal: u = (1 − x)/2 − n.x/4, v = (1 − y)/2 + n.y/4 in NDC.
- The reflection camera's projection is the main camera's. Its clip plane is on and given in clip space: `CameraImp`'s apply copies +0x1F0 to the device (+176), which passes it to `SetClipPlane` unchanged.
- Its view determinant is +1: it is the main camera mirrored through the water and turned upright. Measured in Kingdom Valley, V⁻¹·Vr = (−1, 0, 0) on x and a reflection in y and z by the camera's pitch, so Vr = R·V·G, G the flip of x.

**Cameras** (`Sonicteam::SoX::Scenery::CameraImp`, vtable 0x82046774):
- The fields are the name at +0x04 (always "Unknown" so far), FOV +0x20, aspect width and height +0x24/+0x28, near +0x2C, far +0x30, view +0x50, projection +0x90, projection kind +0x128 (0 perspective, 1 orthographic), clip-plane flag +0x1E0 bit 0 and the plane +0x1F0.
- Its view and projection are stored for column vectors (clip = P·v): the projection's last row is (0, 0, −1, 0). They are uploaded as they are stored, so row k of the matrix is register k: c84–c87 for P, c76–c79 for V. `video_vr.cpp` transposes them into row-vector form (`VRProjectionToRowVectors`, `VRViewToRowVectors`).
- Camera objects are named after their camera type (Main, MainXp, MainSky, Light0…), except on the title screen ("Unknown").
- The title screen's camera has a vertical FOV of 0.7854 (45°), near 1 and far 10000. The gameplay Main camera has the same FOV, near 10 and far 200000. The fields at +0x24/+0x28 read 1.0 and 0.5625, which are not the aspect ratio: P[0][0] = 1.358 gives 16:9.
- `sub_82590A28` rebuilds the projection at +0x90 from the lens, then adds the offsets at +0x12C/+0x130 to P[2][0] and P[2][1]. The setters (far +0x3C, FOV +0x40, near +0x48) call it.
- Slot +0x34, `sub_82590628`, draws the world through the camera. It calls slot +0x38, `sub_82590740`, which applies the view (`sub_8259AE78`), the projection (`sub_8259AE28`) and the clip plane to the render state.

**Camera types**, the render scripts' names by the index the world job holds at +0x38 (the table in `sub_8263FE60`):

| Index | Name | Index | Name |
|---|---|---|---|
| 0 | main | 10 | light3 |
| 1 | mainxp | 11 | reflection0 |
| 2 | mainsky | 12 | reflectionsky |
| 3 | mainpsi | 13 | mainuser0 |
| 4 | mainoc | 14 | mainuser1 |
| 5 | mainglare | 15 | user0 |
| 6 | mainafterpp | 16 | user1 |
| 7 | light, light0 | 17 | not in the table |
| 8 | light1 | 18 | radermap |
| 9 | light2 | | |

**Units:** 1 unit = 1 cm. Object positions in Wave Ocean A's placement span about 120,000 units. In gameplay the Main camera stays 650–800 units behind the player, about 110 above it. The view is right-handed, looking down −z.

**A gameplay frame** (Wave Ocean), in order:
1. `light0`–`light3` into `csm`, orthographic;
2. `main` (several passes), `mainsky` and the water (`Aqua00`), into an unnamed 3840×2160 target;
3. a copy into `framebuffer_hdr`;
4. particles into `framebuffer0`;
5. `mainxp` (`lensflare`);
6. the bloom chain (`framebuffer_1_4_0`…`framebuffer_1_32_1`);
7. `mainglare` (`lensflare`);
8. the HUD into `backbuffer` under MainAfterPP.

Stages with a radar have a `radermap` pass into `radermap`.

**World draw job:**
- 0x44 bytes, constructor `sub_826688B0`, vtable 0x8205071C, process `sub_82668928`.
- The process gets the screen's camera list through its context and takes the camera at the job's index. It calls the camera's draw with the mode (1, 2 or 3, from the flags at +0x3C/+0x3D) and the pass flags at +0x40.
