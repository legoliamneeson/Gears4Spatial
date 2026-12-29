# Gears 4 Spatial 0.2 — Dolby Atmos 7.1.4 Bridge for UWP

**[Audio-only preview guide](Audio-Guide.md)** covers portable setup, rollback, diagnostics, live mix controls, and Home Theater / Headphones modes.

**Status: single-player campaign verified on Gears of War 4 UWP 14.4.0.2.** Supports **Dolby Atmos for Home Theater** and **Dolby Atmos for Headphones** (as well as 5.1/7.1 endpoints with Spatial Sound enabled). It is separate from the Gears Reloaded mod.

### What's New in v0.2.0
- **Dolby Atmos for Headphones & 5.1/7.1 Endpoint Support (`OutputMode=Auto | HomeTheater | Headphones`):** Accepts 2-channel, 6-channel, and 8-channel 48 kHz mastering voices with ITU-R BS.775 fallback downmix matrices; automatically detects DAfH and disables synthesized `HeightAmbience`/`CenterFill` while preserving Wwise's native 7.1.4 bed.
- **Automatic Device & Stream Invalidation Recovery:** Automatically recovers from `AUDCLNT_E_DEVICE_INVALIDATED` / `SPTLAUDCLNT_E_RESOURCES_INVALIDATED` (HDMI handshakes, device switches) while seamlessly falling back to the native downmix during reconnect, plus `IsActive()` checks and clean `SetEndOfStream` teardown.
- **Click-Free Priming, Underrun Decay & Bounded-Latency Recovery:** 20 ms startup cushion, exponential tail decay + 64-sample fade-in on underruns, silent-gap queue trimming, and 64-sample crossfaded catch-up after loading/alt-tab stalls.
- **Upgraded DSP & Live INI Hot-Reload:** 2nd-order Butterworth 320 Hz HPF for `HeightAmbience`, SSE FTZ/DAZ denormal protection, C1-continuous safety clipping above `LinkedLimiter`, optional `BedGainDb`/`CenterGainDb`/`LfeGainDb` trims, and ~600 ms click-free live `SpatialAudio.ini` hot-reload.

The live baseline trace showed Wwise delivering one pre-mixed **8-channel / 48 kHz** stream to XAudio2. The Reloaded source-voice hook cannot recover individual sound positions from that stream. This prototype instead requests a **7.1.4 / 12-channel configuration while Wwise initializes**, then captures that mix through a Windows spatial-audio stream. The test captured the full 12-channel source with all four height channels active. The user reported Atmos, complete clean audio and audible height/surround. Individual source placement and all campaign/effect paths are not exhaustively verified.

## Quick start

See [requirements](#requirements-on-another-pc) before launching. Use Windows x64, the supported UWP game build, and Dolby Atmos for Home Theater or Dolby Atmos for Headphones.

## Run

1. Exit Gears 4 completely.
2. Open **Gears 4 + Atmos.exe** from the extracted folder. UWP games launch through their registered Windows application identity; do not browse to or launch the protected game EXE directly.
3. Enter single-player campaign and listen for complete dialogue, effects and music. Test near elevated sources and check the soundbar's format display if available.
4. Logs are written to **gears4-spatial-logs**. A captured 12-channel source and nonzero height-channel output are necessary checks; an Atmos indicator alone does not establish correct overhead placement.

If Gears is already running, the launcher asks you to close it first. The request for additional channels must happen before audio initialization. If that startup window is missed, it reports the failure instead of claiming the native 7.1 output was fixed.

The prototype changes initialization data in memory through the inspected XAudio2 API call site. It does not patch game code instructions or modify game packages, sound banks, WindowsApps permissions or anti-cheat settings. It is for single-player only.

## ReShade

ReShade is optional. If **ReShade64.dll** or **dxgi.dll** is beside the launcher, the helper attempts to load it early and uses this folder for its configuration. Existing ReShade instances are detected to avoid a duplicate load. With neither DLL present, graphics loading is skipped automatically. Add the matching 64-bit ReShade DLL, INI, presets and shader folders for the desired effects; use the [official ReShade download](https://reshade.me/).

## Stop and recover

Closing Gears ends the helper. An independent Windows process-handle guard also ends a stuck helper after confirmed game exit. If the controller disconnects while the game remains open, the eight-second heartbeat lease stops muting the native output. A native downmix folds all four height inputs into their corresponding lower corners, with a linked limiter for that fallback.

Stopping spatial output keeps the running Wwise mixer configured for 12 channels and uses that native downmix; it is not a complete restoration of the original 8-channel Wwise graph. **Fully exit Gears and launch it through the original shortcut to return to the original audio initialization.** Do not replace a native DLL while the game has it loaded.

The native bridge stays resident until game exit so XAudio2 never calls unloaded effect code. No runtime game file changes need undoing. Existing long-running loops, effect compatibility, channel order, perceptual placement, startup timing and sustained stability still need real-game validation.

## Requirements on another PC

- 64-bit Windows 10/11, with the same **Gears 4 UWP 14.4.0.2** package installed for the signed-in Windows user.
- The launcher checks for a private Python runtime first. See the setup instructions below. Download ReShade separately if you want graphics support.
- Dolby Access configured for **Dolby Atmos for Home Theater** or **Dolby Atmos for Headphones** (48 kHz mastering endpoint in 2ch, 6ch, or 8ch).
- A writable mod folder readable by the UWP process. If an arbitrary extracted location cannot be loaded by the app, use a suitable per-user package-data location or a folder already configured for ReShade UWP. Do not take ownership of WindowsApps or change its permissions.

### Python setup

With Python 3.13 x64, pip and the Python Launcher installed, run `pwsh -File prepare-runtime.ps1` in the repository root. This downloads and verifies Python 3.13.17 and Frida 17.25.1 in a local `runtime` folder. Keep that folder beside the EXE for offline use. The script does not download ReShade. Without the runtime folder, the launcher falls back to registered Python 3.13 with Frida 17.25.1 installed.


## Evidence and limits

The native isolated test passed 12-channel float source creation, all-channel capture, settings restoration, native height downmix and overload limiting. It did not run the Wwise mixer or establish correct game output. A query inside the current UWP process successfully reached the spatial endpoint and reported 20 available dynamic objects. The implementation uses a static 7.1.4 bed, not those dynamic objects.

The original eight-second gameplay trace observed 370 submissions to one 8-channel, 48 kHz XAudio2 source and no individual output-matrix updates. The query reported Wwise channel config 0x63f108 and mastering mask 0x63f. No existing game audio routing was changed for that baseline inspection. A small capability-query DLL may remain resident in that original session until it exits.

Microsoft's Gears 4 enhancement announcement explicitly describes Atmos on Xbox One; it does not prove parity with the inspected UWP build. [Xbox announcement](https://news.xbox.com/en-us/2017/10/23/gears-4-xbox-one-x-enhancements/). The Coalition's GDC presentation describes the game's Wwise/Triton acoustics integration. [GDC session](https://www.gdcvault.com/play/1024008/-Gears-of-War-4). Windows supports spatial output from UWP apps. [Microsoft spatial-audio documentation](https://learn.microsoft.com/en-us/windows/win32/coreaudio/spatial-sound).

## Confirmed campaign result

A 54.25-second campaign capture processed 2,604,000 audio frames with no additional underruns, overflows or clipped samples. The stream recorded 3,254 startup underruns before Wwise began producing audio; those did not increase in the campaign test. ReShade and RenoDX remained loaded. The user confirmed: “Complete and clean, with audible height/surround.” This remains an experimental static 7.1.4 bridge, with longer sessions and other scenes still to test.


## Source and notices

The included binaries are the archived prototype. The native source is in `source`. For a local x64 build with Visual Studio C++ and CMake 3.24 or newer, run:

```bat
cmake -S source -B build -A x64
cmake --build build --config Release
```

The launcher checks the supplied DLL against its recorded SHA-256. A local rebuild may differ. MinHook is bundled under its [BSD license](source/vendor/minhook/LICENSE.txt). The game and Dolby software are separate downloads.

