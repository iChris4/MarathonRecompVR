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
tools/                     XenonRecomp, XenosRecomp (sonicnext-dev forks, submodules), u8extract, ...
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
- The RHI is **plume** (`thirdparty/plume`, renderbag `230c502`).

**Shader constants.**
- The guest writes them through `BeginShaderConstantF4` (`sub_825466E8`).
- At each draw they are flushed: `FlushRenderStateForMainThread` hands them to the render thread, which uploads them in `FlushRenderStateForRenderThread`.
- `SharedConstants` occupy c0 to c19: c17.y is `swappedBlendWeights` and c18 is `clipPlane`. New host shared constants must start at c20.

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

## Adding a user option

1. Declare it in `user/config_def.h`: `CONFIG_DEFINE(section, type, name, default, requiresRestart)`. The variants are `_HIDDEN`, `_LOCALISED`, `_ENUM` and `_ENUM_LOCALISED`.
2. **Enum options:** add the enum to `user/config.h` and its string mapping to `user/config.cpp`.
3. **Localised options:** add entries to `locale/config_locale.cpp` for all six languages: English, Japanese, German, French, Spanish, Italian.
4. **Menu:** to show the option there, edit `ui/options_menu.cpp`. In `OptionsMenuCategory`, `Debug` must stay last.
5. **Reacting to changes:** use the config callbacks, as in `VideoConfigValueChangedCallback`.

## Conventions

- **Formatting:** Allman braces, 4-space indent. New files are LF and UTF-8 without BOM. `core.autocrlf` is on, so files check out as CRLF; don't write a BOM. PowerShell 5.1 `Set-Content -Encoding utf8` adds a BOM, so edit files with the editor tools or Bash instead.
- **Includes:** angle brackets, relative to `MarathonRecomp/`. Every runtime `.cpp` file gets `stdafx.h` as its precompiled header.
- **Logging:** `LOG*` macros from `os/logger.h`, using fmt syntax.
- **Generated files:** never edit `ppc/*`, `shader_cache.cpp`, `*.dxil.h`/`*.spirv.h`, or the BIN2C output under `res/`.

## VR (OpenXR)

The approach, the design notes and the phases are in the plan at `~/.claude/plans/i-d-like-to-make-giggly-wigderson-of-627a56ce-6e90-4e89-a14d-93f78412a1d1.md`. The Unleashed repo's CLAUDE.md, sections "VR (OpenXR)" and "Notes for VR work", records what was learned there.

### Enable
- Pass `--vr`, or set `[VR] VREnabled = true` in `config.toml`.
- The other `[VR]` keys:

  | Key | Meaning |
  |---|---|
  | `VRRenderScale` | Scale of the runtime's recommended eye size; applies after a restart |
  | `VRScreenDistance` | Distance of the floating screen, in metres |
  | `VRScreenWidth` | Width of the floating screen, in metres; it is 16:9 |
  | `VRWorldScale` | Game units per metre of head motion and eye distance, 100 by default (the game's units are centimetres). A larger value makes the world look smaller |
  | `VRCullingFieldOfView` | The vertical field of view, in degrees, that the game culls with in VR. Default 110; the game's own is 45 |

- Hidden keys, which `config.toml` only keeps if they are added by hand:

  | Key | Meaning |
  |---|---|
  | `VRDiagnostics` | Logs the camera markers and passes every 5 s, and writes `vr_shader_constants.txt` (every shader's constant table) to the user folder |
  | `VRDebugEyeOffset` | Desktop stereo test, flat only: the world's main cameras swing sideways by this many game units, with a 4 s period, through the per-eye patch |
  | `VRDebugReplay` | Desktop replay test, flat only: each frame is drawn a second time over itself from its recording, as for the right eye. The picture should look unchanged |

- Without a runtime or headset, the game falls back to flat and logs why.

### Build
- The CMake option `MARATHON_RECOMP_OPENXR` is Windows-only, on by default, and requires D3D12. It defines `MARATHON_RECOMP_OPENXR`.
- It uses vcpkg's `openxr-loader` 1.1.60, linked statically.
- The `xr_*` host shaders are compiled only under the option, because they have no Metal versions.
- Builds without the option get inline no-op stubs from `xr/xr.h`.

### Code: `MarathonRecomp/xr/`, copied from UnleashedRecompVR and adapted
- **`core/`** is vendored verbatim from PrimedGun (`PortVr::OpenXRRuntime`, GPL-3.0-or-later). It is compiled without the PCH and with `MP_ENABLE_OPENXR`.
- **`xr.h/.cpp`** is the `VR` facade.
  - It is D3D12-only for now. `VR::Init(true)`, meaning Vulkan, logs the reason and returns false.
  - A pacing thread always owns xrWaitFrame, xrBeginFrame and xrEndFrame. The game hands frames over in `VR::EndFrame`.
  - Game frames are scheduled 60 a second in headset cycles (`GetCyclesPerGameFrame`): 2 cycles per frame at 120 Hz, and alternately 1 and 2 at 90 Hz. Use 120 Hz.
- **`xr_d3d12.*` and `xr_input.*`** are unchanged from Unleashed.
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
| `CreateHostDevice` | Calls `VR::Init` before creating the device and uses the runtime's adapter. Does not redirect Intel or Wine to Vulkan. Calls `VR::CreateSession` on the direct queue. Creates the output pipeline (`xr_output_ps`, into `VR::GetImageFormat()`) and the mirror pipeline (`xr_blit_ps`). |
| `CheckSwapChain` | Turns window vsync off; the window size never triggers a resize. |
| `BeginCommandList` | Creates the intermediary even while the window is minimised. Creates `g_vrOutputTexture` at the eye image size. Its `ProcRenderCommand` starts recording the frame and snapshots the render state (see "Stereo"). |
| `WaitOnSwapChain` | Calls `VR::BeginFrame`. |
| `Present` | Calls `VR::BeginFrame` and `AcquireImages` before `ExecuteCommandList`, then `VR::EndFrame`. Skips the swapchain wait. The FPS limiter runs only when the headset did not pace the frame. |
| `ProcRenderCommand(ExecuteCommandList)` | `ExecuteVROutput`. For a flat frame: `OutputVRImage` (gamma, stretch, copy into the screen image) → `MirrorVROutput` (window). For a stereo frame: the left eye's `OutputVRImage` and the mirror, then the right eye's replay and its `OutputVRImage` (see "Stereo"). |
| `ComputeViewportDimensions` | Makes the game's screen 16:9, with the pixel count of one eye image. |

### Camera markers and diagnostics: `gpu/video_vr.cpp`
- **Markers** are hooks on the guest thread that renders, enqueued next to the draws:
  - `sub_82668928`, the world's draw job for one camera type (RenderWorld), is wrapped in `RenderCommands::VRBeginPass{cameraIndex, modeFlags, passFlags}` and `VREndPass`.
  - `sub_82590740`, `CameraImp`'s apply, copies the camera (view, projection, lens, clip plane) into a 1024-entry ring and enqueues `VRSetCamera{slot}`.
- **Shaders:** `CreateShader` in `guest_shader.cpp` parses each shader's constant table once into `GuestShader::vr` (`VRShaderInfo`, in `video.h`): the camera registers, and whether it belongs to the 2D set.
- **Surfaces:** `resources.cpp` copies `g_surfaceCreationName` into `GuestBaseTexture::vrName`; the back buffer is named `backbuffer`.
- **Draws:** each draw calls `PrepareVRDraw` → `VROnDraw` while VR is active or a diagnostic key is set. A draw it patches uploads a patched copy of the vertex constants (`VRPatchVertexConstants`), and the next draw re-uploads its own.
- **Which camera a draw uses:** the one the render state holds, which is the last one applied, together with the camera type of the world pass it was applied in. Particles (`pe.fxo`, `AcrobataPrimitive.fxo`) are drawn into `framebuffer0` between world passes without applying a camera, through the last Main or MainXp.
- **The patch:** C = P⁻¹·E·P', with P the held camera's projection in row-vector form. Registers are rewritten as R'_k = Σ_i C[i][k]·R_i for `g_MatWVP`, `g_MatP` and `g_MatVP`. It applies to perspective, non-2D draws through a `main*` camera type.
  - In stereo, E is the eye's transform from the camera's view space (`XrMatrixEyeFromView`, scaled by `VRWorldScale`). P' is P with the eye's frustum (`XrProjectionFrustumTerms`) in [0][0], [1][1], [2][0] and [2][1], keeping the game's depth terms.
  - For `VRDebugEyeOffset`, E is a sideways translation and P' = P.
  - C is cached per camera applied, eye and offset.
- **Logs (`VRDiagnostics`):**
  - every 5 s: draws, perspective draws and those outside the world passes (by shader, camera and target), the marker's P and V compared with c84 and c76, the cameras applied, and the player in the main camera's view;
  - each new frame structure, at most one every 5 s: the passes in order, with camera type, target, draw counts and checks.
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
- **Flat frames** go to the floating screen: frames with no patched draw (menus, movies, loading), frames without views, and split screen.
- **Split screen:** a frame that applies two different main camera objects in `main` world passes stops patching and is drawn flat. So are the next 60 frames after the last one that does. Both changes are logged.
- **Culling:** `sub_82590938` (`CameraImp`'s culling frustum) is wrapped to set a flag. In VR, `CameraImp_SetFOV` then raises the culling field of view to `VRCullingFieldOfView`; the projection keeps the game's 45°.
- **Radial blur** is off in VR (`DisableRadialBlur`).
- **Known for later:**
  - The HUD, ImGui and fades fill each eye's whole view, head-locked (Phase 5).
  - Effects that read the previous frame (luminance adaptation) see the other eye's result.
  - Reflections are drawn from the game camera.
  - The shadow passes are drawn again for the right eye.
  - A dynamic vertex buffer rewritten within a frame would show its last contents in the right eye.
  - `BurnoutBlurFilter`, `MotionBlurFilter` and `DepthOfFieldFilter` stay on.
- **Desktop check:** `VRDebugReplay` exercises restore and replay without a headset.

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

Next phases:
- **Phase 5:** HUD panel and UI.
- **Phase 6:** comfort settings and the options tab.
- **Phase 7:** Vulkan.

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
- **HUD and 2D shaders** are identified by filename: `csd*`, `font`, `gindows`.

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
