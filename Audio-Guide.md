# Gears of War 4 audio preview

For Windows x64 single-player campaign, Microsoft Store / Xbox UWP 14.4.0.2. Use Dolby Atmos for home theater on the default output. This preview has passed isolated audio tests and still needs in-game listening tests. The game and Dolby software are separate downloads.

## Quick start

1. Close the game. Extract the entire audio ZIP to a writable folder. Keep the private runtime beside the launcher. No system Python installation is necessary.
2. Run **Setup.cmd** and press **C** for a diagnostic check. Choose **I** for an optional per-user installation or use the extracted folder directly.
3. Start **Gears 4 + Atmos.exe** from your chosen folder. Keep the launcher running until game exit. Start the game normally to play without the mod.
4. Close the game before changing **SpatialAudio.ini** beside the DLL. Restart after edits.

Setup installs into a separate folder and leaves the game files alone. On update it preserves your INI and launcher preferences, and saves the previous folder. Use **R** from the extracted setup to roll back. The current folder is kept under a retired name. On first-install rollback there is no previous version to restore. Portable mode needs no rollback.

## Listening controls

- HeightGain adjusts the four upper speaker channels together. FrontHeightGain and RearHeightGain multiply the corresponding pair. Each control accepts 0 to 2. Leave at 1 for the native level.
- HeightAmbience sends high-passed side and rear audio to the top speakers when the native height mix is quiet. Start at 0.10. This is synthesized ambience and can carry music. Zero disables it.
- CenterFill moves shared, same-polarity front content toward an inactive center. Try 0.18. Zero disables it. Neither control uses the LFE channel.
- PeakLimiter defaults to 1. LimiterCeiling defaults to 0.98 (range 0.25 to 1). The limiter uses linked gain with a 100 ms release. Hard clipping protection remains when disabled.

## Gears 4

Use a home theater endpoint exposing eight channels at 48 kHz. Headphones and stereo are unsupported. Setup uses a separate folder under the game's LocalState directory so the UWP application can read the files. Leave WindowsApps permissions unchanged.

The available Wwise audio is one 12-channel mix. The mod retains the four height channels. Individual emitter signals are unavailable at this stage, so there are no synthetic moving objects. The original downmix is available if the spatial renderer stops. No ReShade binaries or addons are included.

Compare the same dialogue and outdoor scene with all sends at zero, then adjust one control at a time. Check the channel peaks, underruns and limited_frames in gears4-spatial-logs.

## Campaign diagnostics

Set **Diagnostics=1** under [SpatialAudio] in SpatialAudio.ini before launching. Set it back to 0 to disable measurements. For a clean comparison leave HeightGain and both pair gains at 1, with HeightAmbience and CenterFill at 0. The diagnostic tap reads incoming Wwise frames before these controls, after the capture queue. It never saves raw samples.

Play normally for a minute or two. Try a stationary sound, one slow turn, then a scene with a known overhead sound. Exit the game normally. The launcher writes a timestamped HTML report and matching CSV into **gears4-spatial-logs**. Open the HTML in a browser, or run **Open Audio Report.cmd** to rebuild and open the latest available session. Select a time or jump to a gap to see levels and correlations. After a crash, only completed polls in the JSONL log can be recovered.

The 250 ms windows start at renderer startup. Short blocks count render requests that could not be filled after the first source frame. A gap spanning two windows is counted once, with missing frames assigned to each window. Startup wait counts frames before the first received frame. The report excludes missing samples from RMS and correlation. Buffer depth is an estimate of local queue time, not speaker latency. Correlation requires at least 480 received frames with both signals above −90 dBFS AC RMS. No per-emitter sound or position is available here.
