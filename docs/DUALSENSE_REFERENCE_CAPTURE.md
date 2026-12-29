# Experimental opt-in DualSense reference recording

The existing Sound Training UI learns positive/negative **sound classes**. This prototype does not train a model or change the current haptic signal. It collects paired data for later supervised training.

## Record inside the active Tray bridge (recommended)

Start a normal single-controller APEX 6 Pro bridge from the updated Tray and run a game with native DualSense haptic audio. In the Sound Training section, choose a duration (1–60 seconds; default 30), click **Record DualSense reference**, and confirm the exact detected game process and PID. Return to the game. The bridge records locally without restarting the virtual controller, changing audio routing, or switching the current haptics model. The same session can record more clips after the previous recording finishes saving. The **Stop reference** button ends only the recording; minimizing the dashboard does not stop it. Closing the dashboard requests a recording stop. A completed clip shows valid/total frame counts and can be opened with **Open recording folder**.

This path requires matching newly built engine and Tray executables, an active single-controller bridge owned by this Tray, and a verified running game process. Old, standalone and dual-bridge sessions are refused. The local session token identifies an additive 64-byte IPC control mapping (separate from normal tuning/status); only the session owner can send commands through this UI. The engine validates the request owner, duration and game process creation time, including PID reuse, and derives its own unique output folder under `%LOCALAPPDATA%\ApexSenseBridge\Recordings\DualSenseReference`. There is no arbitrary output path in the IPC. No capture starts on application or bridge startup.

## In-game hotkey and annotation

Choose Ctrl+Alt+F9 (default), F10 or F11 in the reference section, then select **Arm hotkey**. Confirm the game name/PID, maximum clip duration and chosen key. Keep the dashboard open or minimized. The key is registered with Windows only after consent, for ten minutes, for the confirmed game process and current bridge session. Start requires that exact PID in the foreground; press the same key again to stop, or wait for the configured limit. An existing global shortcut collision is reported instead of overriding another binding. **Disarm hotkey** stops/disables it; ending the game, losing/replacing the session, hiding/closing the dashboard or expiration also disarms it. No restart is required per clip.

The nonactivating recording badge updates its seconds-remaining display and reports completion/errors. This ordinary topmost Windows overlay is intended for borderless/windowed games, not exclusive fullscreen (no game injection). After a paired clip finishes, a smaller optional label window appears without automatically taking focus; click it and type a description of the action, then Save or Skip. The exact manually entered text is stored in a new `annotation.json` in that clip's folder (UTF-8; no overwrite, no modification to WAVs or manifest). Multiple completed clips queue their annotation prompts. No label is guessed and no automatic training happens.

## Start a short reference clip manually (CLI alternative)

1. Close any running ApexSenseBridge Tray/bridge session normally. Start a game that actually provides native DualSense haptic audio; note its game process PID from Task Manager. The target PID and its child process tree are the only game-audio sources.
2. Run the new engine from the local build in PowerShell. Use a new directory within an existing parent directory, set the PID to the game's real PID, and choose a duration of 1–60 seconds.

```powershell
.\ApexSenseBridge.exe bridge-triggers --rumble --reference-directory "$env:USERPROFILE\Desktop\DualSense-example-01" --reference-pid 12345 --reference-seconds 10
```

This runs the normal single-controller APEX 6 Pro bridge, not standalone audio mode. Wait for the message `Reference capture started`, then play the chosen effect. The reference auto-stops after the specified duration or if game audio stops. Ctrl+C stops the bridge normally and ends the capture early. No recording takes place when the three reference options are absent. An existing output directory is refused; no files are replaced.

## Files and synchronization

- `game.wav`: stereo 48 kHz float32 process loopback. WASAPI provides the first sample timestamp on the QPC 100-ns timebase. Unreliable timestamps are estimated from callback delivery and flagged.
- `dualsense-1000.wav` and/or `dualsense-2000.wav`: signed 16-bit stereo native haptic block data, **before** the game's input is mixed with generated haptics, amplified, or routed. Actual sample rate is preserved; no 1-to-2 kHz interpolation.
- All WAVs start on one common timeline and have equal nominal duration. Each corresponding `.mask` has 1 byte per frame (1 = real captured sample, 0 = capture gap). Missing samples are zero-filled but not treated as actual silence by the metadata. No file is written for a native rate that never arrived.
- `packets.csv`: per-packet track, rate, estimated/exact sample start and callback delivery timestamps relative to origin, aligned first frame, source frame count, native sequence, flags (1 estimated timestamp; 2 discontinuity; 4 sequence gap; 8 reanchor), copied and overlapping-frame counts. Metadata is bounded; loss is counted.
- `manifest.json`: duration, stop reason, per-rate frame validity and packet counts, callback losses, sequence gaps/duplicates/reanchors. Check actual paired coverage and masks before training. A missing native stream is not a valid reference.

The native compact VIIPER packets contain 8 ms of samples and a sequence number, but **not** a source clock timestamp. Their initial time is estimated from delivery minus 8 ms, then tracked using sequence; after a discontinuity or when drift exceeds 32 ms, it is reanchored. The resulting data requires calibration of the native/game-audio offset and inspection of masks before supervised learning. It is not guaranteed sample-perfect. This recording module uses preallocated buffers, nonblocking try-lock callbacks and writes files only from the recording worker at the end.

No microphone is captured. This feature records only the expressly selected game's local process loopback and original DualSense haptic stream when explicitly enabled. Record clips you are authorized to use, preferably with game music disabled so speech/music does not confound the haptic examples. Do not publish recordings by default. The current model and existing sound-class training remain unchanged.

## Select an existing sound recognition model (ASBE)

The Sound Training section has a non-destructive model selector: Automatic (legacy personal-then-stock), bundled standard, personal, or a chosen ASBE file. **Choose model file...** shows the exact chosen path; **Apply model** validates via the engine recognizer and saves only the selection. It applies at the next bridge start even if audio haptics are initially disabled. No model file is moved, copied or replaced by the selector. Choose Automatic and Apply to restore the previous behavior. If an explicitly chosen file later becomes unreadable or invalid, the engine revalidates and falls back to the bundled standard model, or existing recognizer-disabled rendering if that is unavailable. The active bridge is not interrupted. The separate existing training/reset controls retain their original semantics.

The experimental offline DualSense intensity/texture candidate JSON is **not** an ASBE classifier model and cannot be loaded by this selector. It requires its own compatible safe renderer before any opt-in runtime experiment can take place. Renaming JSON to .asbe will not pass the native parser.
