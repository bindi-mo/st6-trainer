# st6-scanner

Street Fighter 6 match video scanner library. Extracts per-frame telemetry (HP, Drive, SA gauges), player inputs, frame data, round results, and match results from recorded SF6 match videos.

Built with **C++17 + OpenCV 4.12.0** on **Windows (MSVC)**. Produces a DLL (`st6_scanner.dll`) that is bundled into the Tauri desktop app.

---

## Table of Contents

- [Features](#features)
- [Project Structure](#project-structure)
- [Build](#build)
- [Template Pack](#template-pack)
- [API Overview](#api-overview)
  - [Callback-based Streaming API](#callback-based-streaming-api)
- [Data Structures](#data-structures)
  - [ScanConfig](#scanconfig)
  - [FrameTelemetryNew](#frametelemetrynew)
  - [InputEventNew](#inputeventnew)
  - [MoveEventNew](#moveeventnew)
  - [RoundResult / MatchResult](#roundresult--matchresult)
  - [CalibrationResult](#calibrationresult)
  - [ScanHandlers](#scannhandlers)
- [Usage Examples](#usage-examples)
  - [Callback API Example](#callback-api-example)
- [Calibration](#calibration)
- [Round Detection State Machine](#round-detection-state-machine)
- [Quality Gates](#quality-gates)
- [Return Values & Error Handling](#return-values--error-handling)
- [Thread Safety](#thread-safety)
- [License](#license)

---

## Features

| Feature | Description |
|---------|-------------|
| **HP / Drive / SA gauge detection** | Per-frame gauge values for both players (P1/P2), with burnout detection |
| **Input history tracking** | Direction + button glyph recognition per frame, classic/modern control type detection |
| **Frame meter detection** | Startup / active / recovery / advantage frames with 3-frame latching |
| **Round detection** | State machine tracking fight → battle → round end → next round / match end |
| **Character name detection** | Template matching against character name templates |
| **Control type detection** | Classic vs Modern control scheme detection per player |
| **HUD calibration** | Anchor-based calibration of upper/lower HUD Y offsets |
| **Raster normalization** | Letterbox/pillarbox cropping, aspect ratio & isotropy checks, scaling to 1920×1080 |
| **Hardware decoding** | MSMF backend (DXVA2/D3D11VA) with FFmpeg fallback on Windows |

---

## Project Structure

```
scanner-cpp/
├── CMakeLists.txt              # CMake build configuration
├── README.md                   # This file
├── HARDWARE_DECODE.md          # Hardware decoding notes
├── scanner.cpp                 # Main scanner implementation (C API)
├── scanner_api.h               # Public C API header
├── calibration.cpp / .h        # Anchor-based HUD calibration
├── raster_normalizer.cpp / .h  # Frame normalization to 1920x1080
├── input_tracker.cpp / .h      # Input history & control type tracking
├── gauge.cpp / .h              # HP/Drive/SA gauge detection
├── frame_meter.cpp / .h        # Frame meter detection
├── test_smoke.cpp              # Callback API smoke test
├── test_calibration.cpp        # Calibration test
├── test_in_battle.cpp          # Callback API test (in-battle)
├── opencv-4.12.0/              # OpenCV source
├── opencv-build/               # OpenCV build output
└── build/                      # CMake build directory
```

---

## Build

### Prerequisites

- Windows 10 / 11 (x64)
- Visual Studio 2022 Build Tools (MSVC) with C++ Desktop Development workload
- CMake 3.16+

All commands below assume you are in the `scanner-cpp/` directory.

### Step 1: Download & Build OpenCV Statically (`/MT`)

Build OpenCV as a static library with the static runtime (`/MT`, matching `MultiThreaded`) to avoid runtime mismatches and external DLL dependencies. Unnecessary modules and IPP are disabled to prevent link errors.

#### 1.1 Download and Extract OpenCV Source Code

```powershell
# Download OpenCV 4.12.0 zip archive
curl.exe -L "https://github.com/opencv/opencv/archive/refs/tags/4.12.0.zip" -o "opencv-4.12.0.zip"

# Extract archive
Expand-Archive -Path "opencv-4.12.0.zip" -DestinationPath "." -Force

# Optional: Remove zip after extraction
Remove-Item -Force "opencv-4.12.0.zip"
```

#### 1.2 Configure OpenCV

```powershell
mkdir opencv-build
cd opencv-build

# Configure CMake with static runtime (/MT) and disable unused modules
cmake -G "Visual Studio 17 2022" -A x64 `
    -DBUILD_SHARED_LIBS=OFF `
    -DBUILD_opencv_world=ON `
    -DBUILD_opencv_dnn=OFF `
    -DBUILD_opencv_gapi=OFF `
    -DBUILD_opencv_ts=OFF `
    -DBUILD_EXAMPLES=OFF `
    -DBUILD_TESTS=OFF `
    -DBUILD_PERF_TESTS=OFF `
    -DWITH_CUDA=OFF `
    -DWITH_IPP=OFF `
    -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded" `
    -DCMAKE_INSTALL_PREFIX="./install" `
    ../opencv-4.12.0
```

#### 1.3 Build and install OpenCV locally (./install):

```powershell
cmake --build . --config Release --target ALL_BUILD /m
cmake --build . --config Release --target INSTALL /m
```

### Step 2: Build the C++ Scanner DLL (`st6_scanner.dll`)

Return to the `scanner-cpp/` directory (if you're in `opencv-build/`, run `cd ..`), then configure and build:

```powershell
# Configure and build
cmake -S . -B build -A x64
cmake --build build --config Release
```

### Output

| Artifact | Path |
|----------|------|
| Scanner DLL | `scanner-cpp/build/Release/st6_scanner.dll` |
| Import lib | `scanner-cpp/build/Release/st6_scanner.lib` |
| Test executables | `scanner-cpp/build/Release/<test_name>.exe` |

The DLL is automatically copied to `../src-tauri/st6_scanner.dll` after build for Tauri bundling.

### Running Tests

All test executables are built into `build/Release/`. Run them from the `scanner-cpp/` directory with the template pack path and a video file as arguments:

```powershell
# From the scanner-cpp/ directory
.\build\Release\test_smoke.exe <template_pack_path> <video_path>
.\build\Release\test_calibration.exe <template_pack_path> <video_path>
.\build\Release\test_in_battle.exe <template_pack_path> <video_path>
```

| Test | Purpose | Frame Limit |
|------|---------|-------------|
| `test_smoke.exe` | Smoke test — verifies the scanner opens a video and streams basic telemetry (HP, Drive, SA gauges) via the callback API | 200 frames |
| `test_calibration.exe` | Calibration test — verifies anchor-based HUD calibration completes with detected character names and control types | 1 frame (round start only) |
| `test_in_battle.exe` | In-battle test — validates gauge value ranges (HP 0.0–1.0, Drive 0.0–6.0, SA 0–3) during active battle frames | 500 frames |

Example:

```powershell
.\build\Release\test_smoke.exe ..\src-tauri\templates ..\videos\sample_match.mp4
```

---

## Template Pack

The scanner requires a template pack directory containing image templates used for matching. Set `template_pack_path` in `ScanConfig` to point at it.

Expected directory layout:

```
<template_pack_path>/
├── anchor/
│   └── upper_timer_top_edge.png      # HUD anchor template for calibration
├── names/
│   ├── <character1>.png              # Character name templates (P1/P2)
│   ├── <character2>.png
│   └── ...
├── round_logos/
│   ├── fight.png                     # Round start logo
│   ├── round.png                     # Round number logo
│   ├── final_round.png               # Final round logo
│   ├── ko.png                        # Round end (KO) logo
│   ├── time_over.png                 # Round end (time over) logo
│   └── wins.png                      # Match end logo
├── num/                              # Digit templates (frame meter)
│   ├── 0.png ... 9.png
│   └── ...
├── directions/                       # Direction glyph templates
│   ├── 5.png, 8.png, 9.png, 6.png, 3.png, 2.png, 1.png, 4.png, 7.png
│   └── ...
├── buttons/                          # Button glyph templates (classic & modern)
│   ├── classic/
│   └── modern/
└── ...
```

If `names/` or `round_logos/` are missing, character name and round logo detection are gracefully skipped.

---

## API Overview

The library exposes a C ABI (`extern "C"`) so it can be called from C, C++, Rust, C#, Python, etc. Only the **Callback-based Streaming API** is available:

- `scanner_open` / `scanner_scan` / `scanner_close` with `ScanHandlers` callbacks

Both share the same `ScanConfig` and `ScannerHandle` (opaque pointer).

### Version

```c
ScannerVersion scanner_api_version();
```

Returns `{0, 5, 0}` (Phase 5).

```c
const char *scanner_get_last_error();
```

Returns a thread-local error message string after a failed call.

---

## Callback-based Streaming API

### `scanner_open`

```c
ScannerHandle scanner_open(const char* video_path, const ScanConfig* config);
```

Open a video, auto-detect the `fight.png` round-start logo, and seek to it. Returns a handle or `NULL` on failure.

### `scanner_get_total_frames`

```c
int scanner_get_total_frames(ScannerHandle h);
```

Return the total frame count of the video.

### `scanner_scan`

```c
int scanner_scan(ScannerHandle h, const ScanHandlers* handlers);
```

Stream all frames from the current position, invoking callbacks for each frame, round start, round end, and match end. Returns `0` on normal completion, `-1` on error.

### `scanner_close`

```c
void scanner_close(ScannerHandle h);
```

Release the scanner handle.

---

## Data Structures

### ScanConfig

```c
typedef struct
{
    const char *template_pack_path; // UTF-8, caller-owned
    const char *config_json;        // JSON config string, caller-owned
    CalibFailureMode on_calib_failure;
    int frame_stride;               // frame stride (1 = every frame)
    int hud_redetect_interval;      // HUD redetect interval (frames)
    int max_frames;                 // 0 = all frames
} ScanConfig;
```

`CalibFailureMode`:
- `CALIB_FAIL = 0` — fail on calibration error
- `CALIB_ASK = 1` — ask/defer on calibration error

### FrameTelemetryNew

| Field | Type | Description |
|-------|------|-------------|
| `frame_number` | int | Frame number in video |
| `round_index` | int | Current round |
| `hp_p1`, `hp_p2` | double | HP 0.0–1.0 |
| `drive_p1`, `drive_p2` | double | Drive 0.0–6.0 |
| `sa_p1`, `sa_p2` | int | SA 0–3 |
| `burnout_p1`, `burnout_p2` | int | Burnout flag |
| `remaining_time_sec` | int | Remaining round time (seconds) |
| `frame_meter_detected` | int | Frame meter detected flag |

### InputEventNew

| Field | Type | Description |
|-------|------|-------------|
| `frame_number` | int | Frame number |
| `player` | int | 1=P1, 2=P2 |
| `direction` | int | 0=5(neutral), 1=8, 2=9, 3=6, 4=3, 5=2, 6=1, 7=4, 8=7 |
| `direction_held_frames` | int | Direction hold frames |
| `buttons_pressed` | int | Bitmask: bit0=LP, bit1=MP, bit2=HP, bit3=LK, bit4=MK, bit5=HK, bit6=Drive, bit7=SA1, bit8=SA2, bit9=SA3 |
| `buttons_held_frames` | int[10] | Per-button hold frames |
| `input_quality` | float | Input quality 0.0–1.0 |
| `is_modern` | int | 1=Modern, 0=Classic |

### MoveEventNew

| Field | Type | Description |
|-------|------|-------------|
| `frame_number` | int | Frame number |
| `player` | int | 1=P1, 2=P2 |
| `startup_frames` | int | Startup frames |
| `active_frames` | int | Active frames |
| `recovery_frames` | int | Recovery frames |
| `advantage_on_block` | int | Advantage on block |
| `advantage_on_hit` | int | Advantage on hit |
| `move_type` | int | 0=Normal, 1=Special, 2=Super, 3=SA1, 4=SA2, 5=SA3, 6=Drive Impact, … |
| `confidence` | float | Detection confidence |

### RoundResult / MatchResult

**RoundResult** (at round end):

| Field | Type | Description |
|-------|------|-------------|
| `round_index` | int | Round index |
| `winner` | int | 1=P1, 2=P2, 0=Draw |
| `final_hp_p1`, `final_hp_p2` | double | Final HP |
| `final_drive_p1`, `final_drive_p2` | double | Final Drive |
| `final_sa_p1`, `final_sa_p2` | int | Final SA |
| `end_reason` | int | 0=KO, 1=Time Over, 2=Decision |
| `remaining_time_sec` | int | Remaining time |
| `round_duration_frames` | int | Round duration in frames |
| `round_start_frame` | int | Round start frame |
| `round_end_frame` | int | Round end frame |

**MatchResult** (at match end):

| Field | Type | Description |
|-------|------|-------------|
| `match_format` | int | 1=BO1, 3=BO3, 5=BO5 |
| `total_rounds` | int | Total rounds played |
| `match_winner` | int | 1=P1, 2=P2 |
| `p1_wins`, `p2_wins` | int | Win counts |
| `rounds` | RoundResult[5] | Per-round results |

### CalibrationResult

| Field | Type | Description |
|-------|------|-------------|
| `timer_calibration_adjustment_y` | int | Timer Y adjustment (>=0, offset down from `hud_offset::TIMER_TOP_Y`) |
| `sa_calibration_adjustment_y` | int | SA Y adjustment (>=0, offset up from `hud_offset::SA_GAUGE_Y`) |
| `detected_char_p1`, `detected_char_p2` | char[32] | Detected character names |
| `detected_control_type_p1`, `detected_control_type_p2` | char[16] | "classic" / "modern" |
| `timer_base_y` | int | = `hud_offset::TIMER_TOP_Y` + timer_adjustment |
| `sa_base_y` | int | = `hud_offset::SA_GAUGE_Y` - sa_adjustment |
| `calibration_done` | int | 1=complete |

### ScanHandlers

```c
typedef struct
{
    ScannerOnFrame on_frame;
    ScannerOnRoundStart on_round_start;
    ScannerOnRoundEnd on_round_end;
    ScannerOnMatchEnd on_match_end;
    ScannerOnError on_error;
    void* ctx;
} ScanHandlers;
```

Callback signatures:

```c
typedef void (*ScannerOnFrame)(const FrameTelemetryNew* tel, const InputEventNew* inp, const MoveEventNew* mov, void* ctx);
typedef void (*ScannerOnRoundStart)(int round_index, const CalibrationResult* calib, void* ctx);
typedef void (*ScannerOnRoundEnd)(int round_index, const RoundResult* result, void* ctx);
typedef void (*ScannerOnMatchEnd)(const MatchResult* result, void* ctx);
typedef void (*ScannerOnError)(const char* msg, void* ctx);
```

---

## Usage Examples

### Callback API Example

### Callback API Example

```cpp
#include "scanner_api.h"
#include <iostream>

static void on_frame(const FrameTelemetryNew* tel, const InputEventNew* inp,
                     const MoveEventNew* mov, void* ctx)
{
    std::cout << "Frame " << tel->frame_number
              << " round=" << tel->round_index
              << " HP=" << tel->hp_p1 << "/" << tel->hp_p2
              << " Drive=" << tel->drive_p1 << "/" << tel->drive_p2
              << " SA=" << tel->sa_p1 << "/" << tel->sa_p2 << "\n";
}

static void on_round_start(int round_index, const CalibrationResult* calib, void* ctx)
{
    std::cout << "Round " << round_index << " started";
    if (calib && calib->calibration_done) {
        std::cout << " [calib: " << calib->detected_char_p1 << " vs "
                  << calib->detected_char_p2 << "]";
    }
    std::cout << "\n";
}

static void on_round_end(int round_index, const RoundResult* result, void* ctx)
{
    std::cout << "Round " << round_index << " ended: winner=P" << result->winner
              << " reason=" << result->end_reason << "\n";
}

static void on_match_end(const MatchResult* result, void* ctx)
{
    std::cout << "Match ended: winner=P" << result->match_winner
              << " (" << result->p1_wins << "-" << result->p2_wins << ")\n";
}

static void on_error(const char* msg, void* ctx)
{
    std::cerr << "Error: " << msg << "\n";
}

int main(int argc, char* argv[])
{
    if (argc < 2) return 1;

    ScanConfig config = {};
    config.template_pack_path = "../src-tauri/templates";
    config.max_frames = 0;

    ScannerHandle h = scanner_open(argv[1], &config);
    if (!h) {
        std::cerr << "Open failed: " << scanner_get_last_error() << std::endl;
        return 1;
    }

    std::cout << "Total frames: " << scanner_get_total_frames(h) << "\n";

    ScanHandlers handlers = {};
    handlers.ctx = nullptr;
    handlers.on_frame = on_frame;
    handlers.on_round_start = on_round_start;
    handlers.on_round_end = on_round_end;
    handlers.on_match_end = on_match_end;
    handlers.on_error = on_error;

    int ret = scanner_scan(h, &handlers);
    if (ret != 0) {
        std::cerr << "Scan failed: " << scanner_get_last_error() << std::endl;
    }

    scanner_close(h);
    return ret == 0 ? 0 : 1;
}
```

---

## Calibration

At the first round start (callback API), the scanner runs **anchor-based HUD calibration**:

1. Detects the `fight.png` logo to locate the round start frame.
2. Loads anchor templates from `<template_pack_path>/anchor/`.
3. Calibrates the **upper HUD band** (HP/Drive/timer/names) → `top_y_offset_px`.
4. Calibrates the **lower HUD band** (SA/frame meter) → `bottom_y_offset_px`.
5. Detects character names and control types (classic/modern) for both players.
6. Applies quality gates (anchor confidence, prominence, character name confidence, control type confidence).

If calibration fails within 100 frames, the scanner falls back to best-effort detected values or returns an error.

---

## Round Detection State Machine

The scanner tracks match progress through these states:

```
WAIT_FIGHT_LOGO  →  IN_BATTLE  →  WAIT_NEXT_OR_END  →  (WAIT_FIGHT_LOGO | MATCH_ENDED)
```

| State | Trigger | Next State |
|-------|---------|------------|
| `WAIT_FIGHT_LOGO` | `fight.png` detected | `IN_BATTLE` (round_index++) |
| `IN_BATTLE` | `ko.png` or `time_over.png` detected | `WAIT_NEXT_OR_END` |
| `WAIT_NEXT_OR_END` | `round.png` / `final_round.png` detected | `WAIT_FIGHT_LOGO` (next round) |
| `WAIT_NEXT_OR_END` | `wins.png` detected | `MATCH_ENDED` |
| `MATCH_ENDED` | — | Analysis complete |

A minimum interval (`round_timer_gap_frames`, default 300 frames) is enforced between state transitions to prevent false detections.

---

## Quality Gates

Independent thresholds (configurable via `config_json`):

| Gate | Key | Default |
|------|-----|---------|
| Anchor confidence | `anchor_confidence_threshold` | 0.60 |
| Anchor prominence | `anchor_prominence_threshold` | 0.90 |
| Anchor max dx | `anchor_max_dx_px` | 2 |
| Character name confidence | `char_name_confidence_threshold` | 0.60 |
| Control type confidence | `control_type_confidence_threshold` | 0.60 |

Anchor gates are required for calibration to pass. Character name and control type gates are best-effort — warnings are logged but calibration proceeds.

---

## Return Values & Error Handling

| Return | Meaning |
|--------|---------|
| `1` | Success / data available |
| `0` | End of stream / not ready / no data |
| `-1` | Error — call `scanner_get_last_error()` for details |
| `NULL` handle | Creation/open failure — call `scanner_get_last_error()` |

All API functions are wrapped in `try/catch`; exceptions are converted to `-1` return with an error message.

---

## Thread Safety

The error buffer (`scanner_get_last_error`) is **thread-local**. Scanner handles are **not thread-safe** — a single handle should be used by one thread at a time. Create separate handles for concurrent video scanning.

---

## License

Internal project — see repository for licensing details.