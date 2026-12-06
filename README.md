# Continuous Replay Recorder (CRR)
## GENERATIVE AI WAS USED!

Continuous Replay Recorder is an OBS Studio plugin that continuously encodes the active OBS program
output, keeps a bounded pre-recording buffer in RAM, and writes one Matroska (`.mkv`) file with an
optionally resumable stop.

## Supported OBS release

- Target: **OBS Studio 33.0.3**
- Official release: https://github.com/obsproject/obs-studio/releases/tag/33.0.3
- Verification date: **2026-12-06**
- SDK/API: the public libobs output, encoder, hotkey, and settings APIs shipped with OBS 33.0.3.

OBS Studio 33.0.3 was identified as the latest stable release using the official OBS Project GitHub
releases API. The implementation is compatible with the OBS 30.x SDK API present in the Linux build
environment where those APIs are unchanged.

## Recording behavior

1. **BUFFER OFF**: the plugin is idle and does not run its encoders.
2. **BUFFERING**: after explicitly starting the RAM pre-buffer, the plugin keeps the OBS video and
   audio encoders running and retains up to the configured recent history in RAM. No recording
   file or temporary video file is created.
3. **RECORDING**: starting a save writes the available RAM buffer and then appends live encoded
   packets to the same open container file.
4. **GRACE PERIOD**: a stop keeps the file open and routes later packets to a separate RAM buffer.
5. **RESUME**: a second press within the grace period writes the grace packets once and continues
   the existing file and encoder session.
6. **FINALIZE**: when the grace period expires, grace packets are discarded and FFmpeg writes the
   container indexes and closes the file. The RAM pre-buffer continues only if it was left enabled.

The default pre-buffer is 10 seconds and the default grace period is 3 seconds. Saving can begin as
soon as an encoded video keyframe is available, even if the buffer has not yet reached 10 seconds;
the currently available partial history is included. If saving is requested before the first
keyframe arrives, CRR queues the request and starts automatically at the next keyframe.

## Status and controls

The **CRR Controls** dock appears on the right side of the OBS window and contains two stacked
buttons:

- **Start/Stop CRR Buffering** (top): starts or stops RAM pre-buffering. Turning buffering off
  during an active save does not stop or interrupt that save.
- **Start/Stop/Resume CRR Buffer** (bottom): starts saving, stops into the grace period, or resumes
  the open file during the grace period. It is disabled until buffering is active and a video
  keyframe is available.

The save button is gray while idle, blue while writing a file, and yellow during the grace period.
The pre-buffer button is blue while buffering and gray while off. During startup it shows a blue
starting state; if OBS rejects startup, it stays red and its tooltip explains the failure.
If saving cannot start, the save button likewise turns red and shows the reason in its tooltip.

In **Tools → CRR Settings...**, the button location can be switched independently between the
separate **CRR Controls** dock and OBS's built-in **Controls** dock. A second independent option
hides OBS's built-in **Start/Stop Replay Buffer** and **Save Replay** buttons; neither option
changes the other.

OBS frontend hotkeys are registered separately:

- **CRR: Start/Stop RAM pre-buffer**, identifier `crr.toggle_buffer`
- **CRR: Start/Stop/Resume saving**, identifier `crr.toggle_recording`

## Settings

Open **OBS Studio → Tools → CRR Settings...** to configure:

- Pre-buffer duration, default 10 seconds
- Resume grace period, default 3 seconds
- CRR button location (separate dock or the built-in OBS Controls dock)
- Whether to hide OBS's built-in Replay Buffer controls

CRR uses the active OBS profile's recording output path, filename formatting, container, video
encoder/settings, audio encoder/settings, audio track, and rescaling options. Changing those in OBS
therefore changes CRR's next output too; CRR does not maintain duplicate bitrate, codec, keyframe,
or format settings. CRR-specific settings are stored in the active profile and applied by restarting
the encoding pipeline. The dialog is unavailable during recording, the resume grace period, and
finalization, to avoid interrupting an open recording.

OBS's Advanced FFmpeg output and Simple-mode Lossless output are not supported because they do not
provide CRR with the encoded packet streams required by its muxer. CRR reports these configurations
instead of silently substituting different encoders or formats.

## Architecture and muxer choice

- `CapturePipeline` uses OBS's encoded output interface and the active profile's selected recording
  encoders. It starts the encoders only when RAM buffering is enabled and pauses its capture when
  OBS recording is paused.
- `RecorderStateMachine` owns the thread-safe STOPPED, BUFFERING, RECORDING, GRACE, FINALIZING, and ERROR
  transitions.
- `PacketBuffer` uses bounded packet count and memory limits and evicts old packets continuously.
- `Muxer` uses FFmpeg/libavformat to create and keep the selected recording container open
  through the grace period. FFmpeg is used rather than an incomplete custom container writer.
- Disk writes occur in the producer/worker side rather than the OBS hotkey callback.

## Dependencies

- C++17 or newer
- CMake 3.20 or newer
- OBS Studio 33.0.3 or an compatible libobs SDK
- Qt 6 Widgets and the OBS frontend API
- FFmpeg development libraries: `libavformat`, `libavcodec`, `libavutil`

## Linux build

Ubuntu/Debian packages:

```bash
sudo apt-get update
sudo apt-get install cmake g++ libobs-dev qt6-base-dev \
  libavformat-dev libavcodec-dev libavutil-dev
```

Configure and build:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Install the module:

```bash
sudo install -m 0644 build/obs-continuous-replay-recorder.so \
  /usr/lib/obs-plugins/obs-continuous-replay-recorder.so
```

The exact OBS plugin directory on your distribution may differ. Common paths:

- Arch: `/usr/lib/obs-plugins`
- Debian/Ubuntu: `/usr/lib/obs-plugins`
- Flatpak OBS: `~/.var/app/com.obsproject.Studio/config/obs-studio/plugins/`

## Windows 11 x64 build

The Windows CI job checks out OBS Studio 33.0.3, uses OBS's pinned Windows
dependency packages, builds the matching `libobs` and frontend API import
libraries, then builds and tests CRR. Download the `crr-windows-x64` artifact
from the successful **Build and test** workflow run to get
`obs-continuous-replay-recorder.dll`.

For a local build, provide the matching OBS source/build SDK and FFmpeg import
libraries. Set `LIBOBS_INCLUDE_DIR`, `OBS_GENERATED_INCLUDE_DIR`,
`LIBOBS_LIBRARY`, `OBS_FRONTEND_API_INCLUDE_DIR`,
`OBS_FRONTEND_API_LIBRARY`, and `CMAKE_PREFIX_PATH` to their corresponding
paths. Then configure:

```powershell
cmake -S . -B build -A x64 `
  -DLIBOBS_INCLUDE_DIR="C:\obs-studio\libobs" `
  -DOBS_GENERATED_INCLUDE_DIR="C:\obs-studio\build_x64\config" `
  -DLIBOBS_LIBRARY="C:\obs-studio\build_x64\libobs\Release\obs.lib" `
  -DOBS_FRONTEND_API_INCLUDE_DIR="C:\obs-studio\frontend\api" `
  -DOBS_FRONTEND_API_LIBRARY="C:\obs-studio\build_x64\frontend\api\Release\obs-frontend-api.lib" `
  -DCMAKE_PREFIX_PATH="C:\obs-studio\.deps\obs-deps-2026-10-23-x64" `
  -DBUILD_TESTING=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Copy `build\Release\obs-continuous-replay-recorder.dll` to:

```text
C:\ProgramData\obs-studio\plugins\obs-continuous-replay-recorder
```

## macOS build

Use the matching OBS SDK for either Intel or Apple Silicon.

```bash
export OBS_SDK_DIR=/path/to/obs-studio-sdk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Place `obs-continuous-replay-recorder.so` in an OBS plugin bundle's `Contents/MacOS` directory,
or use a standard OBS plugin bundle layout with the module under `~/Library/Application Support/obs-studio/plugins/`.

## Testing

The state-machine test covers explicit buffer start/stop, partial-buffer readiness, recording
start, grace storage, resume, finalization with and without continued buffering, bounded memory,
and concurrent packet/state access.

The mux test writes a synthetic A/V container, closes it through the normal finalization path,
and verifies that FFmpeg can reopen the file and discover streams.

Run `ffprobe` on a generated file for a deeper container check:

```bash
ffprobe -v error -show_format -show_streams recording.mkv
```
