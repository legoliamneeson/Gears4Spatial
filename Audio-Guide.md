# Gears of War 4 audio (v0.2.0)

For Windows x64 single-player campaign, Microsoft Store / Xbox UWP 14.4.0.2. Supports **Dolby Atmos for Home Theater** and **Dolby Atmos for Headphones** (`OutputMode=Auto | HomeTheater | Headphones`). The game and Dolby software are separate downloads.

## Quick start

1. Close the game. Extract the entire audio ZIP to a writable folder. Keep the private runtime beside the launcher. No system Python installation is necessary.
2. Run **Setup.cmd** and press **C** for a diagnostic check. Choose **I** for an optional per-user installation or use the extracted folder directly.
3. Start **Gears 4 + Atmos.exe** from your chosen folder. Keep the launcher running until game exit. Start the game normally to play without the mod.
4. Edit **SpatialAudio.ini** beside the DLL anytime — changes hot-reload live (~600 ms) while playing with click-free gain slewing.

Setup installs into a separate folder and leaves the game files alone. On update it preserves your INI and launcher preferences, and saves the previous folder. Use **R** from the extracted setup to roll back. The current folder is kept under a retired name. On first-install rollback there is no previous version to restore. Portable mode needs no rollback.

## Listening controls

- OutputMode accepts Auto, HomeTheater, or Headphones. Auto detects Dolby Atmos for Headphones and disables synthesized HeightAmbience/CenterFill while keeping Wwise's real 7.1.4 bed.
- BedGainDb, CenterGainDb, and LfeGainDb apply optional dB trims (-12 to +12; 0 is untouched).
- HeightGain adjusts the four upper speaker channels together. FrontHeightGain and RearHeightGain multiply the corresponding pair. Each control accepts 0 to 2. Leave at 1 for the native level.
- HeightAmbience sends 320 Hz 2nd-order Butterworth high-passed side and rear audio to the top speakers when the native height mix is quiet (Home Theater only). Start at 0.10. Zero disables it.
- CenterFill moves shared, same-polarity front content toward an inactive center (Home Theater only). Try 0.18. Zero disables it. Neither control uses the LFE channel.
- PeakLimiter defaults to 1. LimiterCeiling defaults to 0.98 (range 0.25 to 1). The limiter uses linked gain with a 100 ms release plus C1-continuous soft-knee safety protection.

## Gears 4

Use a Dolby Atmos for Home Theater or Dolby Atmos for Headphones endpoint at 48 kHz (2ch, 6ch, or 8ch native mastering endpoint). Setup uses a separate folder under the game's LocalState directory so the UWP application can read the files. Leave WindowsApps permissions unchanged.

The available Wwise audio is one 12-channel mix. The mod retains the four height channels, automatically recovers from HDMI/device invalidation events, and uses click-free priming/fade-in and bounded-latency catch-up. The native downmix fallback remains available if the spatial renderer stops. No ReShade binaries or addons are included in the audio-only package.

Compare the same dialogue and outdoor scene with all sends at zero, then adjust one control at a time. Check the channel peaks, underruns, stream_restarts, and limited_frames in gears4-spatial-logs.

## Campaign diagnostics

Set **Diagnostics=1** under [SpatialAudio] in SpatialAudio.ini before launching. Set it back to 0 to disable measurements. For a clean comparison leave HeightGain and both pair gains at 1, with HeightAmbience and CenterFill at 0. The diagnostic tap reads incoming Wwise frames before these controls, after the capture queue. It never saves raw samples.

Play normally for a minute or two. Try a stationary sound, one slow turn, then a scene with a known overhead sound. Exit the game normally. The launcher writes a timestamped HTML report and matching CSV into **gears4-spatial-logs**. Open the HTML in a browser, or run **Open Audio Report.cmd** to rebuild and open the latest available session. Select a time or jump to a gap to see levels and correlations. After a crash, only completed polls in the JSONL log can be recovered.

The 250 ms windows start at renderer startup. Short blocks count render requests that could not be filled after the first source frame. A gap spanning two windows is counted once, with missing frames assigned to each window. Startup wait counts frames before the first received frame. The report excludes missing samples from RMS and correlation. Buffer depth is an estimate of local queue time, not speaker latency. Correlation requires at least 480 received frames with both signals above −90 dBFS AC RMS. No per-emitter sound or position is available here.
