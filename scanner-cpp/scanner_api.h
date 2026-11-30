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

    // MatchMetadata（1 回のみ） - Legacy API
    typedef struct
    {
        char match_id[64];
        char character_name_p1[32];
        char character_name_p2[32];
        char control_type_p1[16]; // "classic" / "modern" / ""
        char control_type_p2[16];
        int detected_at_frame;
        char source_resolution[32];
        double source_fps;
        int canonical_raster[2];
        int top_y_offset_px;
        int bottom_y_offset_px;
        int offset_snapped;  // 常に 0
        int manual_verified; // -1=null, 0=false, 1=true
        int input_history_available;
        int total_frames;    // 動画の総フレーム数（進行度表示用）
        char attack_property_locale[32]; // "en,ja" 等
        char extracted_at_utc[32];
        char config_version[32];
        char template_pack_version[32];
        char extractor_version[32];
    } MatchMetadata;

    // FrameTelemetry (60Hz each) - Legacy API
    typedef struct
    {
        int frame_index;
        int source_frame_index;
        int64_t timestamp_ms;
        int round_index;
        int hp_reset;
        double hp_p1, drive_p1, sa_p1;
        int in_burnout_p1;
        double hp_p2, drive_p2, sa_p2;
        int in_burnout_p2;
        char quality_flags[16][32];
        int quality_flags_count;
    } FrameTelemetry;

    // InputEvent（セグメント毎） - Legacy API
    typedef struct
    {
        int frame_start, frame_end;
        int frame_span_video;
        int hold_frames;
        int counter_clipped;
        int hold_frames_lower_bound;
        int time_dilation_suspected;
        int resync_used;
        int unknown_glyph;
        int is_preround;
        char player[4];
        int round_index;
        int event_index;
        char directions[8][8];
        int directions_count;
        char buttons[7][8];
        int buttons_count;
        char quality_flags[16][32];
        int quality_flags_count;
    } InputEvent;

    // MoveEvent（ラッチ済みブロック毎） - Legacy API
    typedef struct
    {
        int frame_start, frame_end;
        int round_index;
        int fm_startup_p1, fm_total_p1, fm_advantage_p1;
        int fm_startup_p2, fm_total_p2, fm_advantage_p2;
        int damage_p1, combo_damage_p1;
        int damage_p2, combo_damage_p2;
        char attack_property_p1[16];
        char attack_property_p2[16];
        char attack_property_locale[16];
        double conf;
        char quality_flags[16][32];
        int quality_flags_count;
    } MoveEvent;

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

    // ===== メイン API (Legacy) =====

    // video_path: UTF-8 ファイルパス。config: NULL 可（デフォルト値使用）
    // 戻り値: 成功時はハンドル、失敗時は NULL（scanner_get_last_error で詳細取得）
    SCANNER_API ScannerHandle scanner_create(const char *video_path, const ScanConfig *config);

    // キャリブレーション完了後、最初の telemetry 取得前に呼ぶ
    // 戻り値: 1=成功, 0=失敗（-1 は将来の拡張用に予約）
    SCANNER_API int scanner_get_metadata(ScannerHandle h, MatchMetadata *out);

    // 手動キャリブレーションオフセットを設定（§2.7 / §7.1 準拠）
    // top_y_offset_px / bottom_y_offset_px を手動で上書きし、manual_verified フラグを設定する
    // 戻り値: 1=成功, 0=失敗
    SCANNER_API int scanner_set_manual_offsets(ScannerHandle h, int top_y_offset_px, int bottom_y_offset_px, int manual_verified);

    // イテレータ: 1=成功, 0=終了, -1=エラー（scanner_get_last_error で詳細）
    SCANNER_API int scanner_next_telemetry(ScannerHandle h, FrameTelemetry *out);
    SCANNER_API int scanner_next_input_event(ScannerHandle h, InputEvent *out); // player は構造体内
    SCANNER_API int scanner_next_move_event(ScannerHandle h, MoveEvent *out);

    // Phase 3: 1パス統合イテレータ。1フレーム読み込み → telemetry + input + move を同時に出力
    // 戻り値: 1=成功(データあり), 0=終了, -1=エラー
    SCANNER_API int scanner_next_all(ScannerHandle h, FrameTelemetry *telemetry, InputEvent *input_event, MoveEvent *move_event);

    SCANNER_API void scanner_destroy(ScannerHandle h);

    // ===== New Callback-based Streaming API (Phase 1+) =====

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

#ifdef __cplusplus
}
#endif

#endif // SCANNER_API_H