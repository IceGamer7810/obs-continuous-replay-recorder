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

1. **BUFFERING**: the plugin keeps the OBS video and audio encoders running and retains only the
   most recent pre-buffer in RAM. No recording file or temporary video file is created.
2. **RECORDING**: the first press writes the RAM buffer and then appends live encoded packets to
   the same open Matroska file.
3. **GRACE PERIOD**: a stop keeps the file open and routes later packets to a separate RAM buffer.
4. **RESUME**: a second press within the grace period writes the grace packets once and continues
   the existing file and encoder session.
5. **FINALIZE**: when the grace period expires, grace packets are discarded and FFmpeg writes the
   Matroska indexes and closes the file.

The default pre-buffer is 10 seconds and the default grace period is 3 seconds.

## Status and controls

The plugin registers an OBS frontend hotkey named **CRR: Start/Stop/Resume recording**.
Its hotkey identifier is `crr.toggle_recording`.

Press behavior:

- BUFFERING -> RECORDING
- RECORDING -> GRACE PERIOD
- GRACE PERIOD -> RECORDING
- The plugin logs `BUFFERING`, `RECORDING`, `GRACE PERIOD`, `FINALIZING`, and `ERROR` states.

## Settings

Open **OBS Studio → Tools → CRR Settings...** to configure:

- Pre-buffer duration, default 10 seconds
- Resume grace period, default 3 seconds
- Recording output directory
- Filename format
- Recording container: Matroska (`.mkv`, default) or MPEG-4 (`.mp4`)
- Video bitrate
- Audio bitrate
- Keyframe interval

Settings are stored in the active OBS profile and applied by safely restarting
the encoding pipeline while CRR is buffering. The dialog is unavailable during
recording or the resume grace period, to avoid interrupting an open recording.
The output format can be selected as Matroska (`.mkv`, default) or MPEG-4
(`.mp4`).

Filename format tokens are `%yyyy`, `%MM`, `%dd`, `%HH`, `%mm`, and `%ss`.
The selected container's extension is added automatically.

## Architecture and muxer choice

- `CapturePipeline` uses OBS's encoded output interface and native `obs_x264`/`ffmpeg_aac`
  encoders. It receives packets asynchronously and keeps encoders active in BUFFERING.
- `RecorderStateMachine` owns the thread-safe BUFFERING, RECORDING, GRACE, FINALIZING, and ERROR
  transitions.
- `PacketBuffer` uses bounded packet count and memory limits and evicts old packets continuously.
- `Muxer` uses FFmpeg/libavformat to create and keep the selected Matroska or MPEG-4 muxer open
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
C:\Program Files\obs-studio\obs-plugins\64bit\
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

The state-machine test covers pre-buffer fill and eviction, recording start, live append state,
grace storage, resume, exactly-once grace append, expiration discard, restart, bounded memory, and
concurrent packet/state access.

The mux test writes a synthetic A/V container, closes it through the normal finalization path,
and verifies that FFmpeg can reopen the file and discover streams.

Run `ffprobe` on a generated file for a deeper container check:

```bash
ffprobe -v error -show_format -show_streams recording.mkv
```
