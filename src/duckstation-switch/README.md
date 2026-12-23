# DuckStation for Switch 1.0.10

This Switch port supports WoPlay PS1 sessions and standalone launches. A direct game path in `argv[1]` takes priority. With no path the host opens a matching DuckStation session from WoPlay, or starts the standalone UI if no matching session exists.

## Build

From the repository root in MSYS2 with devkitPro, devkitA64, libnx, portlibs, CMake, Ninja, curl, tar and Python 3 with pip installed, run

```sh
JOBS=8 bash -o igncr scripts/build-switch.sh
```

Initialize the pinned SDK with `git submodule update --init --recursive`. The script builds the WoPlay session library and Vulkan menu in `build-nx/core-sdk`. The SDK supplies the shared controls, rewind timeline, TicoSlang and SPIRV-Reflect. The build links the mesa-switch 26.3.1 NVK Vulkan ICD statically. It uses a VI surface, glslang for GLSL to SPIR-V compilation and the NVK copy engine for uploads and readbacks. EGL and glapi satisfy SDL3 linkage. The renderer uses Vulkan. The build also uses Switch portlibs for FreeType, HarfBuzz, PNG, JPEG, WebP, curl, mbedTLS, bzip2, zstd and zlib. The script fetches and verifies the extra source archives and creates a TTF copy of the WOFF2 icon font under build-nx. It does not change the original font.

Set the MESA_SDK environment variable to override the default `../mesa-switch/mesa-unified-install-26.3.1/opt/devkitpro/portlibs/switch` before running the script. The linker aliases two internal NVK transfer entry points to the copy engine functions from this SDK. Check their signatures when upgrading Mesa. The script localizes Vulkan exports in a generated object under build-nx to avoid collisions with DuckStation's function pointers.

The following CMake path options default to existing checkouts relative to this repository. Pass overrides such as `-DSDLROOT=/path/to/prefix` to the script when needed.

| Option | Workspace path | Input |
| --- | --- | --- |
| GLSLANG | ../woplay-mupen64plus/tico/deps/glslang | glslang C interface |
| GLSLANG_BUILD | ../woplay-mupen64plus/build_glslang_nx | Switch glslang and default resource limits archives |
| SDLROOT | ../nagaa_ppsspp-nx/build-switch-deps/sdl-prefix | Switch SDL3 headers and libSDL3.a |
| SQLITE | ../woplay-mgba/src/third-party/sqlite3 | SQLite amalgamation |
| SPIRV | ../woplay_dolphin-nx/Externals/spirv_cross/SPIRV-Cross | SPIRV-Cross core, GLSL and C API sources |

## Package and launch from WoPlay

The build creates `build-nx/duckstation-switch-1.0.10.zip` and `build-nx/duckstation.nro`. Use the ZIP for WoPlay. The core requires a client with storage paths v1.

Install the complete module package through WoPlay. It includes settings, translations, menu assets and the NRO. Put your PS1 BIOS in `sdmc:/WoPlay/bios/ps1/`. Existing BIOS files are imported without overwriting local files. Launch WoPlay with full application memory and select DuckStation for a PlayStation game. WoPlay supplies the game path, profile, memory card directory and the directory for save states. Press ZL + ZR for the shared pause menu. A confirms and B goes back.

### WoPlay save locations

With Switch user storage initialized by the frontend, the default paths are relative to `sdmc:/WoPlay/`.

| Content | Default location |
| --- | --- |
| PS1 memory card | `saves/<profileId>/ps1/<game-directory>/card1.mcd` |
| PS1 cheats | `cheats/ps1/` |
| PS1 screenshots | `screenshots/<profileId>/ps1/<game-directory>/` |
| Per-player game settings | `config/cores/duckstation/gamesconfig/<profileId>/<uuid>/<serial>.ini` |
| DuckStation save states | `states/<profileId>/duckstation/<game-directory>/` |

The card is written when the game first changes it. An existing `card1.mcd` takes precedence. Otherwise the module can use an existing 128 KiB raw PS1 card with an MC header in place (`<rom>.srm`, `save.srm`, `<rom>.mcr`, `<rom>.mcd`, in that order). Multi-card images and libretro snapshots are left untouched. The state directory contains `slot-N.sav`, `auto-N.sav`, `cycle-N.sav`, matching PNG previews and `slots.ini`. The frontend determines the game directory. New libraries use a filename stem with an identifier or hash. Older libraries can retain a different mapping, and imported saves can point to an external directory. Use the game's file locations in WoPlay to check the actual paths. Without a user storage binding, the SDK can fall back to profile-local directories under `userdata/profiles/`.

The save and load pages share three independent groups. Use L/R to change groups. Each starts at ten slots and supports adding, naming and deleting slots. Manual saves still use `slot-N.sav`. A confirmed exit writes `auto-N.sav` unless disabled. Quick save writes `cycle-N.sav` and quick load reads the newest cycle save. Automatic and quick saves fill empty slots first, then replace the oldest. Keep `slots.ini` and the PNG previews alongside the native saves. Double-tap ZL within three seconds to undo a load when enabled.

Bind fast forward, quick save, quick load and rewind in Controls. Fast forward supports hold or toggle, 1.5x to 4x or unlimited, and a separate volume. The existing dedicated toggle binding still works. Rewind starts recording only after binding the action. Open the timeline with that binding or from the pause menu, select with left/right, press A to restore or B to cancel. Changing the recording settings clears the in-memory history. The limit is 192 MiB for native memory states and thumbnails, so the active number of points can be lower than the requested count.

When launched by WoPlay, the Switch host boots directly into the game and submits a black frame on the game swapchain before compiling pipelines. Native landing and loading screens stay hidden. This does not skip shader compilation or the emulated PS1 boot sequence. The WoPlay pause menu and runtime notifications remain available. Standalone launches retain the native interface and loading progress.

The video thread flushes queued game draws, drains game work and uses the existing Vulkan device and swapchain for the menu. It waits for each menu submission before reusing or freeing the menu buffers. The SDK's single-screen backend runs inline on that thread. When the menu closes the video thread rebinds the VRAM target, read texture, viewport and scissor before the next game draw. Overlay-only edits skip core settings reload. Save previews come from DuckStation's embedded state screenshot, so opening the menu does not require a framebuffer readback.

The custom layout editor samples the paused Vulkan display texture directly. Its image view covers the active VRAM region via normalized coordinates and forces the PS1 mask bit opaque. The menu releases the descriptor after its last submission, then the host destroys the view before restoring the game targets.

Opening the WoPlay menu skips the native pause redraw while the menu owns presentation. The first slot access loads the index for this session. Saving, deleting, expanding and renaming slots update that index directly. Rewind screenshots are collected on the video thread when the timeline opens. The cheat list loads on first use in each pause.

For a hardware pause failure, enable WoPlay file logging at Info or more verbose. Check the last pause request, game queue idle marker and first completed frame fence in `sdmc:/WoPlay/Fronter/logs/ps1/duckstation.log` (or `.log.previous` after one restart). The first layout edit in a menu session logs `PS1 layout preview begin` and `texture=1 presented=1` on success. Keep the game and BIOS out of the report.

For multi-disc games, choose a different disc in the pause menu and confirm whether to keep playing or restart from that disc. Use the default swap without restarting at an in-game disc prompt. Loading a state and undoing a load use the image path and subimage recorded in the state. The drive is restored directly, without a simulated lid event or a reset. If the required image cannot be opened, the load fails and the current game is retained.

The pause menu resets the emulated devices before resuming. In-memory undo snapshots retain the emulated state without a second GPU screenshot. Manual and exit saves use the paused frame. A quick save records the next emulated frame at its boundary without pausing. The video thread copies that frame through a dedicated download buffer, and the writer uses the same pixels for the SAV and PNG. A missing PNG does not invalidate the save. Keep the SAV and slots.ini when testing an upgrade.

To check a quick save on hardware, compare the request, preview, saved frame and completion frame in the log. The preview and saved frame should match. A second press during a write queues one follow-up save. Opening the menu or loading waits for the new index. For menu saves, follow the pause number through to the first game frame submitted after resume. Exit saves finish with shutdown instead of another frame. Test rapid re-entry, cross-disc loads and both settings for automatic exit saves.

By default the core mirrors VRAM in software for reliable save state readbacks. This can cost CPU time. On exit the host releases menu and game resources, then schedules the session return program with the original ID through libnx. WoPlay handles the HOME flag for desktop sessions. Testing the NRO directly in Eden does not exercise an hbmenu chainload.

### Display and controls

WoPlay shows the configured pause chord at startup (default ZL + ZR). Show FPS uses DuckStation's native performance overlay. Fast-forward has a separate indicator. Save and load notices identify the slot. When undo is enabled and available, double-tap ZL within three seconds of loading to undo.

Choose Custom under Display > Aspect ratio and open the layout editor. Drag the game or its handles, or use the position and size controls. Confirm saves a normalized frame for this game. Cancel discards the draft. Selecting a standard aspect ratio keeps the saved custom frame for next time. The preview captures one paused image only when opening the editor. It does not resize the bezel or change save-state thumbnails.

In the Display page, use L/R to open the Overlay and Shader tabs. Local overlay files go in `sdmc:/WoPlay/overlays/ps1/`. A transparent PNG can frame the game above or below its viewport. The shader browser starts at `sdmc:/WoPlay/shaders/retroarch-slang/`. Keep a preset's referenced sources, include files and textures together with the `.slangp` file. Direct `.slang` files work as single-pass stages. The menu also supports stacked layers, parameter overrides and a built-in texture filter mode. DuckStation processes the game image before blending the overlay.

The Controls page uses the shared controller diagram. Select a button and press A to edit, or X for quick binding. Set the 2P controller type under emulation settings to enable the second port. L/R switches between player pages. The diagram includes both sticks. Move right for shortcuts. Existing `Pad1/` and `Hotkeys/` bindings remain in use.

## Standalone mode

Copy `build-nx/duckstation.nro` to `sdmc:/switch/duckstation/duckstation.nro`. Launch through hbmenu with full application memory. Supply your own BIOS under `sdmc:/switch/duckstation/bios/` and disc images under `sdmc:/switch/duckstation/games/`. The first controller is configured automatically. Press both stick buttons to pause. By default Switch B selects and Switch A cancels.

Settings, memory cards and save states live under `sdmc:/switch/duckstation/`. Logging follows the WoPlay advanced.logging settings. The log is `sdmc:/WoPlay/Fronter/logs/ps1/duckstation.log`.

First launch migrates the 0.0.1 interpreter and OpenGL defaults to Recompiler and Vulkan. The Switch/VulkanJITDefaults key prevents repeating the migration. ARM64 JIT uses a 48 MiB libnx CodeMemory allocation with separate writable and executable mappings. RAM blocks check guest code on entry with fastmem disabled. If CodeMemory is unavailable, the log reports fallback to the interpreter for that run.

For an Eden smoke test, disable Eden's GPU Macro JIT in an isolated profile. This leaves the PS1 recompiler enabled. Check the core log for the Mesa version, hardware framebuffer and compiled guest PC. A BIOS startup begins at 0xBFC00000. Use a game with continuous GPU draws. Resume repeatedly with no changes, switch the bezel at 4x, then reopen and close the menu. Confirm that rendering continues and that Eden logs no unmapped GPU reads. Close the session and start another session before exiting.

Physical disc drives, APNG, the desktop debugger and Discord integration are unavailable. Test performance and hbmenu handoff on hardware. BIOS-only sessions without a game serial cannot create a per-game resume state.
