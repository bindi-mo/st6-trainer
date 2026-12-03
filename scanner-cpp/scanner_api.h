#ifndef SCANNER_API_H
#define SCANNER_API_H

#include <cstdint>

#ifdef _WIN32
#ifdef SCANNER_EXPORTS
#define SCANNER_API __declspec(dllexport)
#else
#define SCANNER_API __declspec(dllimport)
#endif
#else
#define SCANNER_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    // ===== Version =====
    typedef struct
    {
        int major, minor, patch;
    } ScannerVersion;
    SCANNER_API ScannerVersion scanner_api_version();

    // ===== エラー =====
    SCANNER_API const char *scanner_get_last_error();

    // ===== 設定 =====
    typedef enum
    {
        CALIB_FAIL = 0,
        CALIB_ASK = 1
    } CalibFailureMode;

    typedef struct
    {
        const char *template_pack_path; // UTF-8, 呼び出し側所有
        const char *config_json;        // JSON 文字列（スキャナー設定）、呼び出し側所有
        CalibFailureMode on_calib_failure;
        int frame_stride;
        int hud_redetect_interval;
        int max_frames; // 0 = 全フレーム
    } ScanConfig;

    // ===== 不透明ハンドル =====
    typedef struct ScannerImpl *ScannerHandle;

    // ===== 出力構造体（POD、固定長配列） =====

    // ===== New Callback-based Streaming API (Phase 1+) =====

    // Frame telemetry (every battle frame)
    typedef struct
    {
        int frame_number;        // Frame number in video (0+)
        int round_index;         // Current round (1+)

        // HP (0.0-1.0)
        double hp_p1, hp_p2;

        // Drive gauge (0.0-6.0)
        double drive_p1, drive_p2;

        // SA gauge (0-3)
        int sa_p1, sa_p2;

        // Burnout state (0/1)
        int burnout_p1, burnout_p2;

        // Remaining time (seconds)
        int remaining_time_sec;

        // Frame meter detection flag
        int frame_meter_detected;
    } FrameTelemetryNew;

    // Input event (every frame, battle only)
    typedef struct
    {
        int frame_number;
        int player;              // 1=P1, 2=P2

        // Direction (8 directions + neutral)
        // 0=5(neutral), 1=8, 2=9, 3=6, 4=3, 5=2, 6=1, 7=4, 8=7
        int direction;
        int direction_held_frames;

        // Button bitmask
        // bit0=LP, bit1=MP, bit2=HP, bit3=LK, bit4=MK, bit5=HK
        // bit6=Drive, bit7=SA1, bit8=SA2, bit9=SA3
        int buttons_pressed;
        int buttons_held_frames[10];

        // Input quality (0.0-1.0)
        float input_quality;

        // Classic/Modern detection
        int is_modern;           // 1=Modern, 0=Classic
    } InputEventNew;

    // Move/frame data (when detected, battle only)
    typedef struct
    {
        int frame_number;
        int player;              // 1=P1, 2=P2

        int startup_frames;
        int active_frames;
        int recovery_frames;
        int advantage_on_block;
        int advantage_on_hit;

        int move_type;           // 0=Normal, 1=Special, 2=Super, 3=SA1, 4=SA2, 5=SA3, 6=Drive Impact, etc.

        float confidence;
    } MoveEventNew;

    // Round result (at round end)
    typedef struct
    {
        int round_index;
        int winner;              // 1=P1, 2=P2, 0=Draw
        double final_hp_p1, final_hp_p2;
        double final_drive_p1, final_drive_p2;
        int final_sa_p1, final_sa_p2;
        int end_reason;          // 0=KO, 1=Time Over, 2=Decision
        int remaining_time_sec;
        int round_duration_frames;
        int round_start_frame;
        int round_end_frame;
    } RoundResult;

    // Match result (at match end)
    typedef struct
    {
        int match_format;        // 1=BO1, 3=BO3, 5=BO5
        int total_rounds;
        int match_winner;        // 1=P1, 2=P2
        int p1_wins, p2_wins;
        RoundResult rounds[5];
    } MatchResult;

    // Calibration result (at first round start)
    typedef struct
    {
        int timer_calibration_adjustment_y;  // >=0 (down only, base 47)
        int sa_calibration_adjustment_y;     // >=0 (up only=subtract, base 987)
        char detected_char_p1[32];
        char detected_char_p2[32];
        char detected_control_type_p1[16];   // "classic" | "modern"
        char detected_control_type_p2[16];
        int timer_base_y;      // = 47 + timer_adjustment
        int sa_base_y;         // = 987 - sa_adjustment
        int calibration_done;  // 1=complete
    } CalibrationResult;

    // Callback type definitions
    typedef void (*ScannerOnFrame)(const FrameTelemetryNew* tel, const InputEventNew* inp, const MoveEventNew* mov, void* ctx);
    typedef void (*ScannerOnRoundStart)(int round_index, const CalibrationResult* calib, void* ctx);
    typedef void (*ScannerOnRoundEnd)(int round_index, const RoundResult* result, void* ctx);
    typedef void (*ScannerOnMatchEnd)(const MatchResult* result, void* ctx);
    typedef void (*ScannerOnError)(const char* msg, void* ctx);

    typedef struct
    {
        ScannerOnFrame on_frame;
        ScannerOnRoundStart on_round_start;
        ScannerOnRoundEnd on_round_end;
        ScannerOnMatchEnd on_match_end;
        ScannerOnError on_error;
        void* ctx;  // User-defined context
    } ScanHandlers;

    // ===== メイン API (Callback-based Streaming API) =====

    // Open video, get metadata, seek to fight.png detection
    // Calibration runs automatically at first round start
    SCANNER_API ScannerHandle scanner_open(const char* video_path, const ScanConfig* config);

    // Get total frame count (known at open time)
    SCANNER_API int scanner_get_total_frames(ScannerHandle h);

    // Resource cleanup
    SCANNER_API void scanner_close(ScannerHandle h);

    // Main analysis function: internally streams all frames, calls callbacks
    // Returns: 0=normal completion, -1=error
    SCANNER_API int scanner_scan(ScannerHandle h, const ScanHandlers* handlers);

    // Debug: Save HP gauge ROI images for a specific frame
    // Seeks to frame_number, normalizes, crops P1/P2 HP ROIs,
    // and saves them as <TEMP>/st6-trainer/hp_p1|p2_f<frame>.png
    // Returns: 0=success, -1=error
    SCANNER_API int scanner_save_roi_hp_gauge(ScannerHandle h, int frame_number);

    // Debug: Save Drive gauge ROI images for a specific frame
    // Seeks to frame_number, normalizes, crops P1/P2 Drive ROIs,
    // and saves them as <TEMP>/st6-trainer/drive_p1|p2_f<frame>.png
    // Returns: 0=success, -1=error
    SCANNER_API int scanner_save_roi_drive_gauge(ScannerHandle h, int frame_number);

    // Debug: Save SA gauge ROI images for a specific frame
    // Seeks to frame_number, normalizes, crops P1/P2 SA ROIs,
    // and saves them as <TEMP>/st6-trainer/sa_p1|p2_f<frame>.png
    // Returns: 0=success, -1=error
    SCANNER_API int scanner_save_roi_sa_gauge(ScannerHandle h, int frame_number);

#ifdef __cplusplus
}
#endif

#endif // SCANNER_API_H