// This file gets included in both config.h and config.cpp, with their own macros changing
// the preprocessed output. The header is only going to have the declarations this way.

CONFIG_DEFINE_ENUM_LOCALISED("System", ELanguage, Language, ELanguage::English, true);
CONFIG_DEFINE_ENUM_LOCALISED("System", EVoiceLanguage, VoiceLanguage, EVoiceLanguage::English, false);
CONFIG_DEFINE_LOCALISED("System", bool, Subtitles, true, false);
CONFIG_DEFINE_LOCALISED("System", bool, Hints, true, false);
CONFIG_DEFINE_LOCALISED("System", bool, ControlTutorial, true, false);
CONFIG_DEFINE_LOCALISED("System", bool, Autosave, true, false);
CONFIG_DEFINE_LOCALISED("System", bool, AchievementNotifications, true, false);
CONFIG_DEFINE("System", bool, ShowConsole, false, false);

CONFIG_DEFINE_ENUM_LOCALISED("Input", ECameraRotationMode, HorizontalCamera, ECameraRotationMode::Reverse, false);
CONFIG_DEFINE_ENUM_LOCALISED("Input", ECameraRotationMode, VerticalCamera, ECameraRotationMode::Normal, false);
CONFIG_DEFINE_LOCALISED("Input", float, MouseSensitivity, 0.5f, false);
CONFIG_DEFINE_LOCALISED("Input", bool, MouseAutoCenter, true, false);
CONFIG_DEFINE("Input", float, MouseAutoCenterTime, 2.5f, false);
CONFIG_DEFINE_LOCALISED("Input", bool, AllowBackgroundInput, false, false);
CONFIG_DEFINE_ENUM_LOCALISED("Input", EControllerIcons, ControllerIcons, EControllerIcons::Auto, false);
CONFIG_DEFINE_ENUM_LOCALISED("Input", ELightDash, LightDash, ELightDash::X, false);

// TODO: action remapping!!
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_South, SDL_SCANCODE_SPACE, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_East, SDL_SCANCODE_ESCAPE, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_West, SDL_SCANCODE_LSHIFT, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_North, SDL_SCANCODE_E, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_DPadUp, SDL_SCANCODE_UP, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_DPadDown, SDL_SCANCODE_DOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_DPadLeft, SDL_SCANCODE_LEFT, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_DPadRight, SDL_SCANCODE_RIGHT, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_Start, SDL_SCANCODE_RETURN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_Back, SDL_SCANCODE_BACKSPACE, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftTrigger, SDL_SCANCODE_Q, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightTrigger, SDL_SCANCODE_F, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftShoulder, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightShoulder, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftStick, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftStickUp, SDL_SCANCODE_W, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftStickDown, SDL_SCANCODE_S, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftStickLeft, SDL_SCANCODE_A, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_LeftStickRight, SDL_SCANCODE_D, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightStick, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightStickUp, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightStickDown, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightStickLeft, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", SDL_Scancode, Keyboard_RightStickRight, SDL_SCANCODE_UNKNOWN, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_South, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_East, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_West, EMouseInput::LeftClick, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_North, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_DPadUp, EMouseInput::WheelUp, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_DPadDown, EMouseInput::WheelDown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_DPadLeft, EMouseInput::X1, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_DPadRight, EMouseInput::X2, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_Start, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_Back, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftTrigger, EMouseInput::MiddleClick, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightTrigger, EMouseInput::RightClick, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftShoulder, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightShoulder, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftStick, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftStickUp, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftStickDown, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftStickLeft, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_LeftStickRight, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightStick, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightStickUp, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightStickDown, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightStickLeft, EMouseInput::Unknown, false);
CONFIG_DEFINE_ENUM("Bindings", EMouseInput, Mouse_RightStickRight, EMouseInput::Unknown, false);

CONFIG_DEFINE_LOCALISED("Audio", float, MasterVolume, 1.0f, false);
CONFIG_DEFINE_LOCALISED("Audio", float, MusicVolume, 0.6f, false);
CONFIG_DEFINE_LOCALISED("Audio", float, EffectsVolume, 0.6f, false);
CONFIG_DEFINE_ENUM_LOCALISED("Audio", EChannelConfiguration, ChannelConfiguration, EChannelConfiguration::Stereo, false);
CONFIG_DEFINE_LOCALISED("Audio", bool, MuteOnFocusLost, true, false);
CONFIG_DEFINE_LOCALISED("Audio", bool, MusicAttenuation, false, false);

CONFIG_DEFINE("Video", std::string, GraphicsDevice, "", true);
CONFIG_DEFINE_ENUM("Video", EGraphicsAPI, GraphicsAPI, EGraphicsAPI::Auto, true);
CONFIG_DEFINE("Video", int32_t, WindowX, CONFIG_WINDOWPOS_CENTRED, false);
CONFIG_DEFINE("Video", int32_t, WindowY, CONFIG_WINDOWPOS_CENTRED, false);
CONFIG_DEFINE_LOCALISED("Video", int32_t, WindowSize, -1, false);
CONFIG_DEFINE("Video", int32_t, WindowWidth, 1280, false);
CONFIG_DEFINE("Video", int32_t, WindowHeight, 720, false);
CONFIG_DEFINE_ENUM("Video", EWindowState, WindowState, EWindowState::Normal, false);
CONFIG_DEFINE_LOCALISED("Video", int32_t, Monitor, 0, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", EAspectRatio, AspectRatio, EAspectRatio::Auto, false);
CONFIG_DEFINE_LOCALISED("Video", float, ResolutionScale, 1.0f, false);
CONFIG_DEFINE_LOCALISED("Video", bool, Fullscreen, true, false);
CONFIG_DEFINE_LOCALISED("Video", bool, VSync, true, false);
CONFIG_DEFINE_ENUM("Video", ETripleBuffering, TripleBuffering, ETripleBuffering::Auto, false);
CONFIG_DEFINE_LOCALISED("Video", int32_t, FPS, 60, false);
CONFIG_DEFINE("Video", bool, ShowFPS, false, false);
CONFIG_DEFINE("Video", uint32_t, MaxFrameLatency, 2, false);
CONFIG_DEFINE_LOCALISED("Video", float, Brightness, 0.5f, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", EAntiAliasing, AntiAliasing, EAntiAliasing::MSAA4x, false);
CONFIG_DEFINE_LOCALISED("Video", bool, TransparencyAntiAliasing, true, false);
CONFIG_DEFINE("Video", uint32_t, AnisotropicFiltering, 16, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", EShadowResolution, ShadowResolution, EShadowResolution::x4096, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", EReflectionResolution, ReflectionResolution, EReflectionResolution::Half, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", ERadialBlur, RadialBlur, ERadialBlur::Original, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", ECutsceneAspectRatio, CutsceneAspectRatio, ECutsceneAspectRatio::Original, false);
CONFIG_DEFINE_ENUM_LOCALISED("Video", EUIAlignmentMode, UIAlignmentMode, EUIAlignmentMode::Edge, false);

CONFIG_DEFINE("VR", bool, VREnabled, false, true);

// The eyes' resolution, as a scale of the one the runtime recommends (applied
// at once), and the floating screen for menus, loading screens, movies and
// cutscenes: its distance and width, in metres (it is 16:9).
CONFIG_DEFINE_LOCALISED("VR", float, VRRenderScale, 1.0f, false);
CONFIG_DEFINE_LOCALISED("VR", float, VRScreenDistance, 2.5f, false);
CONFIG_DEFINE_LOCALISED("VR", float, VRScreenWidth, 3.0f, false);

// Game units per metre of head motion and eye distance (the game's units are
// centimetres: a larger value makes the world look smaller), and the field of
// view the game culls with in VR (vertical, in whole degrees; the headset
// sees more than the game's 45).
CONFIG_DEFINE_LOCALISED("VR", float, VRWorldScale, 100.0f, false);
CONFIG_DEFINE_LOCALISED("VR", int32_t, VRCullingFieldOfView, 110, false);

// The HUD panel in frames drawn per eye: its distance in front of the game
// camera and its width, in metres (its height follows the game's screen).
CONFIG_DEFINE_LOCALISED("VR", float, VRHudDistance, 1.5f, false);
CONFIG_DEFINE_LOCALISED("VR", float, VRHudWidth, 1.4f, false);

// The horizon lock: the eyes look out of the game camera without its roll,
// or without its pitch and roll, so that only the head tilts the view.
CONFIG_DEFINE_LOCALISED("VR", bool, VRLockRoll, true, false);
CONFIG_DEFINE_LOCALISED("VR", bool, VRLockPitch, false, false);

// Cutscenes drawn by the game go on the floating screen, as the game frames
// them, instead of around the player (movies always do).
CONFIG_DEFINE_LOCALISED("VR", bool, VRCutsceneScreen, true, false);

// Single-pass stereo: both eyes drawn at once, into targets with a layer per
// eye, instead of the frame being drawn again for the right eye (applied at
// start-up).
CONFIG_DEFINE_LOCALISED("VR", bool, VRSinglePass, false, true);

// VR diagnostics, only written to config.toml by hand: the camera and pass
// logs and vr_shader_constants.txt; the desktop stereo test, swinging the
// world's cameras sideways by this many game units (flat only); the desktop
// replay test, drawing each frame a second time over itself from its
// recording, as for the right eye, with its HUD drawn apart and laid back
// over it, as for the HUD panel (flat only); the single-pass stereo desktop
// test, drawing both eyes' layers, the window showing the right eye's and
// the eye offset test moving only that eye (flat only, applied at start-up).
CONFIG_DEFINE_HIDDEN("VR", bool, VRDiagnostics, false, false);
CONFIG_DEFINE_HIDDEN("VR", float, VRDebugEyeOffset, 0.0f, false);
CONFIG_DEFINE_HIDDEN("VR", bool, VRDebugReplay, false, false);
CONFIG_DEFINE_HIDDEN("VR", bool, VRDebugSinglePass, false, true);

// VR: the draws upload only the float constant registers their shaders'
// constant tables declare, instead of all of them (only written to
// config.toml by hand, applied at start-up). Off: it saved no measurable
// time (see CLAUDE.md, single-pass stereo's Phase 4).
CONFIG_DEFINE_HIDDEN("VR", bool, VRPartialConstantUploads, false, true);

CONFIG_DEFINE_LOCALISED("Codes", bool, AlwaysUnlockedDebugSettings, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, AlwaysExitVehicles, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, AlwaysHaveHighSpeed, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, AlwaysHaveInvincibility, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, AlwaysHoldPhysicsObjects, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, BootDirectlyToTitle, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, BootDirectlyToDevTitle, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableBoundAttack, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableHammerAttack, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableHomingRecovery, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableOmegaLauncher, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableOmegaLockOnShot, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllablePsychoShock, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableSpinKick, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableTeleportDash, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ControllableTornadoAttack, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableAmigoChangeCutscenes, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableChaosAttack, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableCheckpoints, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableClimbFromJump, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableKingdomValleyMist, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableLives, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableLowResolutionFont, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableMidairSpinningClaw, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisablePedestrianAnimationLOD, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisablePushState, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableRoundedCorners, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableSandJump, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableSuperSwitchDelay, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, DisableTitleInputDelay, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, E3ChainJumpSpeed, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, E3CheckpointBehavior, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, E3RespawnTime, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, EnableDebugMode, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, FixEnvironmentMaps, true, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, FixOmegaShotCollision, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, FixPowerUpJingleDuration, true, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, FixWaterSliderSound, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, IncreasedChaosBlastRange, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, IncreasedHeatKnuckleRange, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, MidairControlForMachSpeed, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, MidairControlForSnowboards, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreChainJumpFlips, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreChaosBoostJump, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreChaosSpearFlips, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreContextualHUDColors, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreDemoCameraMode, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreHomingFlips, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreHomingGravity, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreHomingSpam, false, false)
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreLoadingTransition, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestorePauseMissionText, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreRingExplosionPhysics, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreRotationInterpolation, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreSilverBossThrow, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, RestoreSonicActionGauge, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, SlidingAttackRetainsSpeed, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, TailsGauge, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, ToggleUIOnF8, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, UnlimitedSlidingAttack, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, UnlimitedSpinningClaw, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, UnlockSnowboardControl, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, UseOfficialTitleOnTitleBar, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, UseOriginalAchievementText, false, false);
CONFIG_DEFINE_LOCALISED("Codes", bool, UsePS3TypoFixes, true, false);

CONFIG_DEFINE("Update", time_t, LastChecked, 0, false);
