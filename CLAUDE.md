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
| `BeginCommandList` | Creates the intermediary even while the window is minimised. Creates `g_vrOutputTexture` at the eye image size. |
| `WaitOnSwapChain` | Calls `VR::BeginFrame`. |
| `Present` | Calls `VR::BeginFrame` and `AcquireImages` before `ExecuteCommandList`, then `VR::EndFrame`. Skips the swapchain wait. The FPS limiter runs only when the headset did not pace the frame. |
| `ProcRenderCommand(ExecuteCommandList)` | `ExecuteVROutput` → `OutputVRImage` (gamma, stretch, copy into the headset image) → `MirrorVROutput` (window). |
| `ComputeViewportDimensions` | Makes the game's screen 16:9, with the pixel count of one eye image. |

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

Next phases:
- **Phase 3:** camera discovery and markers.
- **Phase 4:** stereo by frame replay.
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
These come from an offline read of the shader archives.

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
