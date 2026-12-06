#include "scanner_api.h"
#include "calibration.h"
#include "raster_normalizer.h"
#include "input_tracker.h"
#include "gauge.h"
#include "frame_meter.h"
#include "hud_offset.h"
#include <opencv2/core.hpp>
#include <opencv2/videoio.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <string>
#include <cstring>
#include <ctime>
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <sstream>
#include <memory>
#include <algorithm>
#include <filesystem>

using namespace cv;
using namespace std;
using namespace st6;

// Thread-local error buffer
static thread_local string g_last_error;

// Simple JSON parser for scanner_config.json
struct ScannerConfig
{
    int canonical_width = 1920;
    int canonical_height = 1080;
    double fps = 60.0;
    int rows_visible = 19;
    int fm_latch_frames = 3;
    int gauge_occluded_threshold = 10;

    // Calibration
    CalibrationConfig calib_config = {
        0.00, // upper_band_y_start
        0.25, // upper_band_y_end
        0.70, // lower_band_y_start
        1.00, // lower_band_y_end
        32,   // search_x_tolerance_px
        0.60, // confidence_threshold (lowered from 0.90 for better template matching)
        0.10, // prominence_threshold
        2,    // max_dx_px
        0.80, // consensus_survival_min
        2     // consensus_vote_window_px
    };

    // Template thresholds
    double threshold_display = 0.85;
    double threshold_calibration = 0.90;
    double threshold_frame_meter = 0.90;
    double threshold_input_glyph = 0.90;
    double threshold_attack_property = 0.90;

    // Round detection thresholds
    int round_timer_gap_frames = 300; // ラウンド間の最小フレーム間隔
    int round_duration_frames = 5940; // 1ラウンドの想定フレーム数（99秒 @60fps）

    // Max frames for scanning (0 = all frames)
    int max_frames = 0;

    // === Quality Gates (Independent Settings) ===
    // Anchor gates
    double anchor_confidence_threshold = 0.60; // TM_CCOEFF_NORMED confidence
    double anchor_prominence_threshold = 0.90; // Peak prominence
    int anchor_max_dx_px = 2;                  // Horizontal deviation tolerance (px)

    // Character name gate
    double char_name_confidence_threshold = 0.60; // Template match confidence

    // Control type gate
    double control_type_confidence_threshold = 0.60; // InputTracker confidence

    // match_format auto-detected from video (no config needed)

    // Metadata
    string config_version = "cfg-1.0";
    string template_pack_version = "sf6-ui-2026.11";
    string extractor_version = "0.1.0";
};

// Character name template entry
struct CharNameTemplate
{
    string name;
    Mat template_img;
};

// Internal scanner state
struct ScannerImpl
{
    VideoCapture cap;
    double fps;
    int total_frames;
    int current_frame;

    string template_pack_path;
    ScannerConfig config;

    // Debug: Save gauge ROI images when enabled
    bool debug_save_roi;

    // Calibration
    unique_ptr<Calibration> calibration;
    bool calibration_done;
    int top_y_offset;
    int bottom_y_offset;
    double upper_confidence;
    double lower_confidence;

    // Raster normalizer
    unique_ptr<RasterNormalizer> normalizer;

    // Input tracker (Phase 3)
    unique_ptr<InputTracker> input_tracker;
    bool input_tracker_initialized;
    int input_frame_counter; // 入力イベント用フレームカウンタ

    // Gauge detectors (Phase 4/5/6 - SA, HP, Drive)
    unique_ptr<SaGaugeDetector> sa_gauge_detector;
    unique_ptr<HpGaugeDetector> hp_gauge_detector;
    unique_ptr<DriveGaugeDetector> drive_gauge_detector;
    bool gauge_detectors_initialized;

    // Frame meter detector (Phase 4)
    unique_ptr<FrameMeterDetector> frame_meter_detector;
    bool frame_meter_detector_initialized;

    // Frame buffer for calibration
    Mat first_frame;
    bool has_first_frame;
    int round_start_frame;  // Frame number when fight.png was detected (round start)

    // Character name templates (Phase 5)
    vector<CharNameTemplate> char_templates;
    bool char_templates_loaded;

    // Round logo templates (Phase 5)
    vector<CharNameTemplate> round_logo_templates;
    bool round_logo_templates_loaded;

    // Round detection state machine (New callback-based API)
    enum class RoundState
    {
        WAIT_FIGHT_LOGO,  // fight.png 待機（対戦開始）
        IN_BATTLE,        // 対戦中 - HP、ドライブ、入力を追跡
        WAIT_NEXT_OR_END, // ko.png/time_over.png 検出後：round.png/final_round.png(次ラウンド) または wins.png(対戦終了) 待機
        MATCH_ENDED       // wins.png 検出：解析全終了
    };

    RoundState current_round_state;
    bool match_ended; // wins.png 検出で true になり解析を終了

    // キャリブレーション中のログ (完了時にまとめて出力)
    std::vector<std::string> calib_notes;

    double prev_hp_p1;
    double prev_hp_p2;
    int round_index;
    bool round_initialized;
    int last_reset_frame; // 前回のラウンドリセット検出フレーム

    // Character name detection state
    bool character_names_detected;
    string detected_char_p1;
    string detected_char_p2;
    int char_name_match_x_p1; // P1 match position within ROI (for debug save)
    int char_name_match_x_p2; // P2 match position within ROI (for debug save)

    // Control type icon locations (for character name ROI calculation)
    cv::Point ctrl_icon_loc_p1;
    cv::Point ctrl_icon_loc_p2;

    // Calibration state (100 frames after fight.png)
    int calibration_frames;
    string pending_char_p1;
    string pending_char_p2;
    string pending_control_type_p1;
    string pending_control_type_p2;
    double best_char_conf_p1;
    double best_char_conf_p2;
    double best_ctrl_conf_p1;
    double best_ctrl_conf_p2;

    // Callback handlers (for scanner_scan)
    ScanHandlers *scan_handlers;
    void *scan_ctx;

    // Round/Match results for callbacks
    RoundResult current_round_result;
    MatchResult current_match_result;
    CalibrationResult current_calibration_result;

    ScannerImpl() : fps(0), total_frames(0), current_frame(0),
                    debug_save_roi(false),
                    calibration_done(false), top_y_offset(0), bottom_y_offset(0),
                    upper_confidence(0.0), lower_confidence(0.0),
                    has_first_frame(false),
                    input_tracker_initialized(false), input_frame_counter(0),
                    gauge_detectors_initialized(false),
                    frame_meter_detector_initialized(false),
                    char_templates_loaded(false),
                    round_logo_templates_loaded(false),
                    current_round_state(RoundState::WAIT_FIGHT_LOGO),
                    match_ended(false),
                    prev_hp_p1(1.0), prev_hp_p2(1.0),
                    round_index(0),
                    round_initialized(false),
                    last_reset_frame(-config.round_timer_gap_frames - 1),
                    character_names_detected(false),
                    detected_char_p1(""),
                    detected_char_p2(""),
                    char_name_match_x_p1(0),
                    char_name_match_x_p2(0),
                    round_start_frame(0),
                    calibration_frames(0),
                    pending_char_p1(""),
                    pending_char_p2(""),
                    pending_control_type_p1(""),
                    pending_control_type_p2(""),
                    best_char_conf_p1(0.0),
                    best_char_conf_p2(0.0),
                    best_ctrl_conf_p1(0.0),
                    best_ctrl_conf_p2(0.0),
                    scan_handlers(nullptr),
                    scan_ctx(nullptr) {}

    ~ScannerImpl()
    {
        if (cap.isOpened())
        {
            cap.release();
        }
    }

    bool open_video(const char *path, const ScanConfig *cfg)
    {
        // Try MSMF backend first for hardware decoding (DXVA2/D3D11VA on Windows)
        cap.open(path, cv::CAP_MSMF);
        if (!cap.isOpened())
        {
            // Fallback to default backend (FFmpeg)
            cap.open(path);
            if (!cap.isOpened())
            {
                last_error = "Failed to open video: " + string(path);
                return false;
            }
            else
            {
                std::cerr << "[Scanner] Opened with default backend (FFmpeg)" << std::endl;
            }
        }
        else
        {
            std::cerr << "[Scanner] Opened with MSMF backend (hardware decode via DXVA2/D3D11VA)" << std::endl;
        }

        fps = cap.get(CAP_PROP_FPS);
        if (fps <= 0)
            fps = 60.0;
        total_frames = (int)cap.get(CAP_PROP_FRAME_COUNT);
        current_frame = 0;

        // Store template pack path from config
        if (cfg && cfg->template_pack_path)
        {
            template_pack_path = cfg->template_pack_path;
        }

        // Store debug flag
        if (cfg)
        {
            debug_save_roi = (cfg->debug_save_roi != 0);
        }

        // Initialize normalizer
        normalizer = make_unique<RasterNormalizer>(config.canonical_width, config.canonical_height);

        return true;
    }

    // Parse simple JSON config (extract numeric values)
    void parse_config_json(const char *json_str)
    {
        if (!json_str)
            return;

        string json(json_str);

        // Simple extraction of key values (not full JSON parser)
        // In production, use a proper JSON library like nlohmann/json

        // Extract calibration parameters
        auto extract_double = [&](const string &key, double &out)
        {
            size_t pos = json.find("\"" + key + "\"");
            if (pos != string::npos)
            {
                pos = json.find(":", pos);
                if (pos != string::npos)
                {
                    pos++;
                    while (pos < json.length() && isspace(json[pos]))
                        pos++;
                    size_t end = json.find_first_of(",}", pos);
                    if (end != string::npos)
                    {
                        try
                        {
                            out = stod(json.substr(pos, end - pos));
                        }
                        catch (...)
                        {
                            // Ignore parse errors
                        }
                    }
                }
            }
        };

        auto extract_int = [&](const string &key, int &out)
        {
            size_t pos = json.find("\"" + key + "\"");
            if (pos != string::npos)
            {
                pos = json.find(":", pos);
                if (pos != string::npos)
                {
                    pos++;
                    while (pos < json.length() && isspace(json[pos]))
                        pos++;
                    size_t end = json.find_first_of(",}", pos);
                    if (end != string::npos)
                    {
                        try
                        {
                            out = stoi(json.substr(pos, end - pos));
                        }
                        catch (...)
                        {
                            // Ignore parse errors
                        }
                    }
                }
            }
        };

        // Extract values (with safe defaults)
        extract_double("fps", config.fps);
        extract_int("rows_visible", config.rows_visible);
        extract_int("fm_latch_frames", config.fm_latch_frames);

        // Calibration config
        extract_double("confidence_threshold", config.calib_config.confidence_threshold);
        extract_double("prominence_threshold", config.calib_config.prominence_threshold);
        extract_int("max_dx_px", config.calib_config.max_dx_px);
        extract_double("consensus_survival_min", config.calib_config.consensus_survival_min);
        extract_int("consensus_vote_window_px", config.calib_config.consensus_vote_window_px);
        extract_int("search_x_tolerance_px", config.calib_config.search_x_tolerance_px);

        // Round detection config
        extract_int("round_timer_gap_frames", config.round_timer_gap_frames);
        extract_int("round_duration_frames", config.round_duration_frames);

        // Max frames for scanning
        extract_int("max_frames", config.max_frames);

        // Quality Gates (Independent Settings)
        extract_double("anchor_confidence_threshold", config.anchor_confidence_threshold);
        extract_double("anchor_prominence_threshold", config.anchor_prominence_threshold);
        extract_int("anchor_max_dx_px", config.anchor_max_dx_px);
        extract_double("char_name_confidence_threshold", config.char_name_confidence_threshold);
        extract_double("control_type_confidence_threshold", config.control_type_confidence_threshold);

        cout << "[Scanner] Config parsed: " << config.canonical_width << "x" << config.canonical_height
             << " fps=" << config.fps << endl;
    }

    // Load character name templates from names/ directory (Phase 5)
    void load_char_name_templates()
    {
        if (char_templates_loaded)
            return;

        namespace fs = std::filesystem;
        fs::path names_dir = fs::path(template_pack_path) / "names";
        if (!fs::exists(names_dir))
        {
            cout << "[Scanner] Character names directory not found: " << names_dir << endl;
            char_templates_loaded = true;
            return;
        }

        for (const auto &entry : fs::directory_iterator(names_dir))
        {
            if (entry.path().extension() == ".png")
            {
                Mat tmpl = imread(entry.path().string(), IMREAD_COLOR);
                if (!tmpl.empty())
                {
                    CharNameTemplate ctmpl;
                    ctmpl.name = entry.path().stem().string();
                    ctmpl.template_img = tmpl;
                    char_templates.push_back(move(ctmpl));
                }
            }
        }

        char_templates_loaded = true;
        cout << "[Scanner] Loaded " << char_templates.size() << " character name templates" << endl;
    }

    // Load round-related logo templates from templates/round_logos/ directory (Phase 5)
    // 対象: round_1.png, round_2.png, final_round.png, ko.png, time_over.png など
    void load_round_logo_templates()
    {
        if (round_logo_templates_loaded)
        {
            cout << "[Scanner] load_round_logo_templates: already loaded, returning (templates_count=" << round_logo_templates.size() << ")" << endl;
            return;
        }

        namespace fs = std::filesystem;
        fs::path logos_dir = fs::path(template_pack_path) / "round_logos";
        if (!fs::exists(logos_dir))
        {
            cout << "[Scanner] load_round_logo_templates: Round logos directory not found: " << logos_dir << endl;
            round_logo_templates_loaded = true;
            return;
        }

        for (const auto &entry : fs::directory_iterator(logos_dir))
        {
            if (entry.path().extension() == ".png")
            {
                string full_path = entry.path().string();
                string stem = entry.path().stem().string();
                Mat tmpl = imread(full_path, IMREAD_COLOR);
                if (!tmpl.empty())
                {
                    CharNameTemplate ctmpl;
                    ctmpl.name = stem;
                    ctmpl.template_img = tmpl;
                    round_logo_templates.push_back(move(ctmpl));
                }
                else
                {
                    cout << "[Scanner] Failed to load image: " << full_path << endl;
                }
            }
        }

        round_logo_templates_loaded = true;
        cout << "[Scanner] load_round_logo_templates: Loaded " << round_logo_templates.size() << " round logo templates" << endl;
    }

    // Match round logo against templates (Phase 5)
    // Returns matched logo name (e.g. "round_1", "round_2", "final_round") or empty string
    string match_round_logo(const Mat &frame, int x_start, int x_end, int y_start, int y_end)
    {
        static int call_count = 0;
        call_count++;
        // cout << "[Scanner] match_round_logo #" << call_count << ": called with x=[" << x_start << "," << x_end << "] y=[" << y_start << "," << y_end << "] frame_size=" << frame.cols << "x" << frame.rows << " templates_count=" << round_logo_templates.size() << endl;
        if (round_logo_templates.empty())
        {
            cout << "[Scanner] match_round_logo: no templates loaded!" << endl;
            return "";
        }

        Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
        if (roi.empty())
        {
            cout << "[Scanner] match_round_logo: ROI is empty!" << endl;
            return "";
        }

        Mat gray_roi;
        if (roi.channels() == 3)
            cvtColor(roi, gray_roi, COLOR_BGR2GRAY);
        else
            gray_roi = roi.clone();

        double best_conf = 0.0;
        string best_name;

        for (const auto &tmpl : round_logo_templates)
        {
            Mat gray_tmpl;
            if (tmpl.template_img.channels() == 3)
                cvtColor(tmpl.template_img, gray_tmpl, COLOR_BGR2GRAY);
            else
                gray_tmpl = tmpl.template_img.clone();

            // テンプレートが ROI より大きい場合はスキップ
            if (gray_tmpl.cols > gray_roi.cols || gray_tmpl.rows > gray_roi.rows)
            {
                continue;
            }

            Mat result;
            matchTemplate(gray_roi, gray_tmpl, result, TM_CCOEFF_NORMED);
            double min_val, max_val;
            Point min_loc, max_loc;
            minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

            if (max_val > best_conf)
            {
                best_conf = max_val;
                best_name = tmpl.name;
            }
        }

        // 信頼度閾値（0.85 以上でマッチとみなす）
        if (best_conf > 0.85)
            return best_name;

        return "";
    }

    // 指定名テンプレートのサイズを動的に取得（見つからなければ false）
    bool get_template_size(const string &name, int &w, int &h) const
    {
        for (const auto &tmpl : round_logo_templates)
        {
            if (tmpl.name == name)
            {
                w = static_cast<int>(tmpl.template_img.cols);
                h = static_cast<int>(tmpl.template_img.rows);
                return true;
            }
        }
        return false;
    }

    // 指定テンプレートが ROI 内で検出されるか（スコアを返す、見つからなければ -1）
    double match_single_template(const Mat &gray_roi, const string &name) const
    {
        for (const auto &tmpl : round_logo_templates)
        {
            if (tmpl.name != name)
                continue;

            Mat gray_tmpl;
            if (tmpl.template_img.channels() == 3)
                cvtColor(tmpl.template_img, gray_tmpl, COLOR_BGR2GRAY);
            else
                gray_tmpl = tmpl.template_img.clone();

            if (gray_tmpl.cols > gray_roi.cols || gray_tmpl.rows > gray_roi.rows)
                return -1.0;

            Mat result_mat;
            matchTemplate(gray_roi, gray_tmpl, result_mat, TM_CCOEFF_NORMED);
            double min_val, max_val;
            Point min_loc, max_loc;
            minMaxLoc(result_mat, &min_val, &max_val, &min_loc, &max_loc);
            return max_val;
        }
        return -1.0;
    }

    bool skip_black_frame(const Mat &frame) const
    {
        Mat gray;
        if (frame.channels() == 3)
            cvtColor(frame, gray, COLOR_BGR2GRAY);
        else
            gray = frame.clone();

        double min_val, max_val;
        minMaxLoc(gray, &min_val, &max_val);
        if (max_val < 10.0)
        {
            return true;
        }

        return false;
    }

    // ラウンド開始ロゴ（fight.png）を検出（スコアを返す、テンプレ無し/ROI外は -1）
    // ROI サイズはテンプレートファイルから動的に取得する（固定値は使わない）
    double detect_fight_logo(const Mat &frame, int roi_x, int roi_y) const
    {
        int w = 0, h = 0;
        if (!get_template_size("fight", w, h) || w <= 0 || h <= 0)
        {
            cout << "[Scanner] detect_fight_logo: fight template not found or invalid size" << endl;
            return -1.0;
        }

        const int margin = 50;
        int x_start = std::max(0, roi_x - margin);
        int y_start = std::max(0, roi_y - margin);
        int x_end = std::min(frame.cols, roi_x + w + margin);
        int y_end = std::min(frame.rows, roi_y + h + margin);
        if (x_start >= x_end || y_start >= y_end)
            return -1.0;

        Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
        if (roi.empty())
            return -1.0;

        Mat gray_roi;
        if (roi.channels() == 3)
            cvtColor(roi, gray_roi, COLOR_BGR2GRAY);
        else
            gray_roi = roi.clone();

        return match_single_template(gray_roi, "fight");
    }

    // ラウンド番号ロゴ（round.png / final_round.png）を検出（マッチしたテンプレート名を返す、見つからなければ空文字）
    // ROI はフレーム全体を対象とする（テンプレートマッチングで位置を特定）
    string detect_round_number_logo(const Mat &frame) const
    {
        if (round_logo_templates.empty())
        {
            cout << "[Scanner] detect_round_number_logo: no templates loaded!" << endl;
            return "";
        }

        Mat gray_frame;
        if (frame.channels() == 3)
            cvtColor(frame, gray_frame, COLOR_BGR2GRAY);
        else
            gray_frame = frame.clone();

        double best_conf = 0.0;
        string best_name;

        for (const auto &tmpl : round_logo_templates)
        {
            // round と final_round のみ対象（fight, ko, time_over, wins は除外）
            if (tmpl.name != "round" && tmpl.name != "final_round")
                continue;

            Mat gray_tmpl;
            if (tmpl.template_img.channels() == 3)
                cvtColor(tmpl.template_img, gray_tmpl, COLOR_BGR2GRAY);
            else
                gray_tmpl = tmpl.template_img.clone();

            if (gray_tmpl.cols > gray_frame.cols || gray_tmpl.rows > gray_frame.rows)
                continue;

            Mat result;
            matchTemplate(gray_frame, gray_tmpl, result, TM_CCOEFF_NORMED);
            double min_val, max_val;
            Point min_loc, max_loc;
            minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

            if (max_val > best_conf && max_val > 0.60)
            {
                best_conf = max_val;
                best_name = tmpl.name;
            }
        }

        return best_name;
    }

    // ラウンド終了ロゴ（ko.png / time_over.png）を検出（マッチしたテンプレート名を返す、見つからなければ空文字）
    string detect_round_end_logo(const Mat &frame) const
    {
        if (round_logo_templates.empty())
        {
            cout << "[Scanner] detect_round_end_logo: no templates loaded!" << endl;
            return "";
        }

        Mat gray_frame;
        if (frame.channels() == 3)
            cvtColor(frame, gray_frame, COLOR_BGR2GRAY);
        else
            gray_frame = frame.clone();

        double best_conf = 0.0;
        string best_name;

        for (const auto &tmpl : round_logo_templates)
        {
            // ko と time_over のみ対象
            if (tmpl.name != "ko" && tmpl.name != "time_over")
                continue;

            Mat gray_tmpl;
            if (tmpl.template_img.channels() == 3)
                cvtColor(tmpl.template_img, gray_tmpl, COLOR_BGR2GRAY);
            else
                gray_tmpl = tmpl.template_img.clone();

            if (gray_tmpl.cols > gray_frame.cols || gray_tmpl.rows > gray_frame.rows)
                continue;

            Mat result;
            matchTemplate(gray_frame, gray_tmpl, result, TM_CCOEFF_NORMED);
            double min_val, max_val;
            Point min_loc, max_loc;
            minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

            if (max_val > best_conf && max_val > 0.60)
            {
                best_conf = max_val;
                best_name = tmpl.name;
            }
        }

        return best_name;
    }

    // 対戦終了ロゴ（wins.png）を検出（ROI: x=720, y=906、スコアを返す、見つからなければ -1）
    double detect_wins_logo(const Mat &frame, int roi_x, int roi_y) const
    {
        int w = 0, h = 0;
        if (!get_template_size("wins", w, h) || w <= 0 || h <= 0)
        {
            cout << "[Scanner] detect_wins_logo: wins template not found or invalid size" << endl;
            return -1.0;
        }

        const int margin = 50;
        int x_start = std::max(0, roi_x - margin);
        int y_start = std::max(0, roi_y - margin);
        int x_end = std::min(frame.cols, roi_x + w + margin);
        int y_end = std::min(frame.rows, roi_y + h + margin);
        if (x_start >= x_end || y_start >= y_end)
            return -1.0;

        Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
        if (roi.empty())
            return -1.0;

        Mat gray_roi;
        if (roi.channels() == 3)
            cvtColor(roi, gray_roi, COLOR_BGR2GRAY);
        else
            gray_roi = roi.clone();

        return match_single_template(gray_roi, "wins");
    }

    // 毎フレームのラウンド検出（legacy API 用）
    // ステートマシンベースのラウンド検出ロジック
    bool update_round_state(const Mat &frame, double hp_p1, double hp_p2, int *hp_reset_out)
    {
        if (hp_reset_out)
            *hp_reset_out = 0;

        // テンプレートがロードされていればロードする
        if (!round_logo_templates_loaded)
        {
            load_round_logo_templates();
        }

        // MATCH_ENDED 状態では何もしない
        if (current_round_state == RoundState::MATCH_ENDED)
        {
            return false;
        }

        if (!round_initialized)
        {
            prev_hp_p1 = hp_p1;
            prev_hp_p2 = hp_p2;
            round_initialized = true;
            last_reset_frame = current_frame;
            current_round_state = RoundState::WAIT_FIGHT_LOGO;
            return false;
        }

        int frames_since_reset = current_frame - last_reset_frame;

        // 最小間隔チェック（誤検出防止）
        bool min_interval_passed = (frames_since_reset >= config.round_timer_gap_frames);

        switch (current_round_state)
        {
        case RoundState::WAIT_FIGHT_LOGO:
        {
            // fight.png を検出したら IN_BATTLE へ（round_index インクリメント）
            double fight_conf = detect_fight_logo(frame, 529, 370);
            if (fight_conf > 0.60 && min_interval_passed)
            {
                round_index++;
                last_reset_frame = current_frame;
                current_round_state = RoundState::IN_BATTLE;
                cout << "[Scanner] Fight logo detected at frame " << current_frame
                     << " (round " << round_index << " started)" << endl;
            }
            break;
        }

        case RoundState::IN_BATTLE:
        {
            // ko.png / time_over.png を検出したら WAIT_NEXT_OR_END へ
            string round_end_logo = detect_round_end_logo(frame);
            if (!round_end_logo.empty() && min_interval_passed)
            {
                current_round_state = RoundState::WAIT_NEXT_OR_END;
                last_reset_frame = current_frame;
                cout << "[Scanner] Round end logo detected: " << round_end_logo
                     << " at frame " << current_frame
                     << " (round " << round_index << " ended)" << endl;
            }
            break;
        }

        case RoundState::WAIT_NEXT_OR_END:
        {
            // round.png / final_round.png を検出したら次のラウンドへ（WAIT_FIGHT_LOGO へ）
            string round_logo = detect_round_number_logo(frame);
            if (!round_logo.empty() && min_interval_passed)
            {
                current_round_state = RoundState::WAIT_FIGHT_LOGO;
                cout << "[Scanner] Next round logo detected: " << round_logo
                     << " at frame " << current_frame
                     << " -> waiting for fight (round " << round_index + 1 << ")" << endl;
            }
            // wins.png を検出したら MATCH_ENDED（解析全終了）
            else
            {
                double wins_conf = detect_wins_logo(frame, 720, 906);
                if (wins_conf > 0.60 && min_interval_passed)
                {
                    current_round_state = RoundState::MATCH_ENDED;
                    match_ended = true;
                    cout << "[Scanner] Wins logo detected at frame " << current_frame
                         << " -> match ended" << endl;
                }
            }
            break;
        }

        case RoundState::MATCH_ENDED:
        {
            // 何もしない（解析終了）
            break;
        }
        }

        prev_hp_p1 = hp_p1;
        prev_hp_p2 = hp_p2;

        return false;
    }

    // Match character name against templates (Phase 5)
    string match_character_name(const Mat &frame, int x_start, int x_end, int y_start, int y_end)
    {
        if (char_templates.empty())
            return "";

        Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
        if (roi.empty())
            return "";

        Mat gray_roi;
        if (roi.channels() == 3)
            cvtColor(roi, gray_roi, COLOR_BGR2GRAY);
        else
            gray_roi = roi.clone();

        string best_name;
        double best_conf = 0.0;

        for (const auto &ctmpl : char_templates)
        {
            Mat gray_tmpl;
            if (ctmpl.template_img.channels() == 3)
                cvtColor(ctmpl.template_img, gray_tmpl, COLOR_BGR2GRAY);
            else
                gray_tmpl = ctmpl.template_img.clone();

            // Resize template to match ROI height
            double scale = static_cast<double>(gray_roi.rows) / static_cast<double>(gray_tmpl.rows);
            Mat resized_tmpl;
            resize(gray_tmpl, resized_tmpl, Size(), scale, scale, INTER_AREA);

            if (resized_tmpl.cols > gray_roi.cols || resized_tmpl.rows > gray_roi.rows)
                continue;

            Mat result;
            matchTemplate(gray_roi, resized_tmpl, result, TM_CCOEFF_NORMED);
            double min_val, max_val;
            Point min_loc, max_loc;
            minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

            // cout << "[Scanner] match_character_name: template=" << ctmpl.name << " conf=" << max_val << endl;

            if (max_val > best_conf && max_val > 0.10)
            {
                best_conf = max_val;
                best_name = ctmpl.name;
            }
        }

        return best_name;
    }

    // Detect Y offsets from real gauge positions (Phase 5)
    // Scans the first valid frame to find the actual Y positions of HP and SA gauges
    // Perform calibration on first frame
    bool perform_calibration()
    {
        if (calibration_done)
        {
            return true;
        }

        if (!has_first_frame)
        {
            // ラウンド開始フレームを動的に検出（fight.png でテンプレートマッチング）
            // ユーザー指定位置: fight.png x=529, y=370（サイズはテンプレートから動的取得）
            // 1000フレーム以内に検出できなければエラー
            Mat frame;
            int max_attempts = 1000;

            cap.set(CAP_PROP_POS_FRAMES, 0);

            // ラウンドロゴテンプレートを読み込み
            load_round_logo_templates();

            // fight.png のサイズをテンプレートから動的に取得（固定値は使わない）
            int fight_w = 0, fight_h = 0;
            if (!get_template_size("fight", fight_w, fight_h) || fight_w <= 0 || fight_h <= 0)
            {
                g_last_error = "fight.png template not found or invalid size";
                cout << "[Scanner] Error: " << g_last_error << endl;
                return false;
            }
            const int fight_x = 529;
            const int fight_y = 370;
            const int fight_margin = 50;
            cout << "[Scanner] fight.png template size=" << fight_w << "x" << fight_h
                 << " roi origin=(" << fight_x << "," << fight_y << ")" << endl;

            bool found_round_start = false;
            int detected_round_start_frame = -1;

            for (int i = 0; i < max_attempts; i++)
            {
                if (!cap.read(frame) || frame.empty())
                {
                    break;
                }

                int x_start = std::max(0, fight_x - fight_margin);
                int y_start = std::max(0, fight_y - fight_margin);
                int x_end = std::min(frame.cols, fight_x + fight_w + fight_margin);
                int y_end = std::min(frame.rows, fight_y + fight_h + fight_margin);
                if (x_start >= x_end || y_start >= y_end)
                    continue;

                Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
                if (roi.empty())
                    continue;

                Mat gray_roi;
                if (roi.channels() == 3)
                    cvtColor(roi, gray_roi, COLOR_BGR2GRAY);
                else
                    gray_roi = roi.clone();

                double conf = match_single_template(gray_roi, "fight");
                if (conf > 0.60)
                {
                    detected_round_start_frame = i;
                    found_round_start = true;
                    cout << "[Scanner] Round start detected at frame " << i
                         << " (logo=fight, conf=" << conf << ")" << endl;
                    break;
                }
            }

            if (!found_round_start)
            {
                g_last_error = "Could not detect round start frame after " + to_string(max_attempts) + " attempts";
                cout << "[Scanner] Error: " << g_last_error << endl;
                return false;
            }

            // ラウンド開始フレームを first_frame として保存
            cap.set(CAP_PROP_POS_FRAMES, detected_round_start_frame);
            if (!cap.read(frame) || frame.empty())
            {
                g_last_error = "Failed to read round start frame";
                return false;
            }

            first_frame = frame.clone();
            has_first_frame = true;

            // 実際のスキャンはラウンド開始フレーム（fight.png検出フレーム）から継続
            current_frame = detected_round_start_frame;
            round_start_frame = detected_round_start_frame;  // Store the fight.png detection frame

            // ラウンド1開始として状態マシンを初期化（fight.pngは既に検出済み）
            round_index = 1;
            last_reset_frame = detected_round_start_frame;
            current_round_state = RoundState::IN_BATTLE;
            round_initialized = true;
            cout << "[Scanner] Round state initialized: IN_BATTLE at frame " << detected_round_start_frame
                 << " (round_index=" << round_index << ")" << endl;
        }

        cout << "[Scanner] Starting anchor-based calibration..." << endl;

        // Initialize Calibration class with template pack path and config
        if (!calibration)
        {
            calibration = make_unique<Calibration>(template_pack_path, config.calib_config);
        }

        // Load anchor templates
        if (!calibration->load_templates())
        {
            g_last_error = "Failed to load calibration anchor templates";
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        // Calibrate upper HUD (HP/Drive/Timer/Names)
        CalibrationAnchorResult upper_result = calibration->calibrate_upper(first_frame);
        if (!upper_result.upper_success)
        {
            g_last_error = "E_CALIB_UPPER_FAILED: " + upper_result.error_message;
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        // Calibrate lower HUD (SA/FrameMeter)
        CalibrationAnchorResult lower_result = calibration->calibrate_lower(first_frame);
        if (!lower_result.lower_success)
        {
            g_last_error = "E_CALIB_LOWER_FAILED: " + lower_result.error_message;
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        // キャリブレーション中のログを完了後にまとめて出力
        for (const auto &note : upper_result.notes)
            calib_notes.push_back(note);
        for (const auto &note : lower_result.notes)
            calib_notes.push_back(note);

        // Store calibration results
        top_y_offset = upper_result.top_y_offset;
        bottom_y_offset = lower_result.bottom_y_offset;
        upper_confidence = upper_result.upper_confidence;
        lower_confidence = lower_result.lower_confidence;

        // Phase 5: Load character name templates
        load_char_name_templates();

        // Phase 5: Load round logo templates
        load_round_logo_templates();

        calibration_done = true;

        // キャリブレーション中のログを完了後にまとめて出力
        for (const auto &note : calib_notes)
            cout << note << endl;
        calib_notes.clear();

        cout << "[Scanner] Anchor-based calibration complete: top_y_offset=" << top_y_offset
             << " bottom_y_offset=" << bottom_y_offset
             << " (upper_conf=" << upper_confidence << ", lower_conf=" << lower_confidence << ")" << endl;

        return true;
    }

    string last_error;
};

// ===== C API Implementation =====

extern "C"
{

    SCANNER_API ScannerVersion scanner_api_version()
    {
        return {0, 5, 0}; // Phase 5
    }

    SCANNER_API const char *scanner_get_last_error()
    {
        return g_last_error.c_str();
    }

    // ===== New Callback-based Streaming API Implementation =====

    // Helper: Find fight.png frame and seek to it
    static bool find_fight_frame(ScannerImpl *impl)
    {
        Mat frame;
        int max_attempts = 1000;

        impl->cap.set(CAP_PROP_POS_FRAMES, 0);
        impl->load_round_logo_templates();

        int fight_w = 0, fight_h = 0;
        if (!impl->get_template_size("fight", fight_w, fight_h) || fight_w <= 0 || fight_h <= 0)
        {
            g_last_error = "fight.png template not found or invalid size";
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }
        const int fight_x = 529;
        const int fight_y = 370;
        const int fight_margin = 50;
        cout << "[Scanner] fight.png template size=" << fight_w << "x" << fight_h
             << " roi origin=(" << fight_x << "," << fight_y << ")" << endl;

        bool found_round_start = false;
        int detected_round_start_frame = -1;

        for (int i = 0; i < max_attempts; i++)
        {
            if (!impl->cap.read(frame) || frame.empty())
            {
                break;
            }

            int x_start = std::max(0, fight_x - fight_margin);
            int y_start = std::max(0, fight_y - fight_margin);
            int x_end = std::min(frame.cols, fight_x + fight_w + fight_margin);
            int y_end = std::min(frame.rows, fight_y + fight_h + fight_margin);
            if (x_start >= x_end || y_start >= y_end)
                continue;

            Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
            if (roi.empty())
                continue;

            Mat gray_roi;
            if (roi.channels() == 3)
                cvtColor(roi, gray_roi, COLOR_BGR2GRAY);
            else
                gray_roi = roi.clone();

            double conf = impl->match_single_template(gray_roi, "fight");
            if (conf > 0.60)
            {
                detected_round_start_frame = i;
                found_round_start = true;
                cout << "[Scanner] Round start detected at frame " << i
                     << " (logo=fight, conf=" << conf << ")" << endl;
                break;
            }
        }

        if (!found_round_start)
        {
            g_last_error = "Could not detect round start frame after " + to_string(max_attempts) + " attempts";
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        // Seek to fight frame
        impl->cap.set(CAP_PROP_POS_FRAMES, detected_round_start_frame);
        if (!impl->cap.read(frame) || frame.empty())
        {
            g_last_error = "Failed to read round start frame";
            return false;
        }

        impl->first_frame = frame.clone();
        impl->has_first_frame = true;
        impl->current_frame = detected_round_start_frame;
        impl->round_start_frame = detected_round_start_frame;  // Store the fight.png detection frame

        // Initialize round state
        impl->round_index = 1;
        impl->last_reset_frame = impl->round_start_frame;
        impl->current_round_state = ScannerImpl::RoundState::WAIT_FIGHT_LOGO;
        impl->round_initialized = true;
        cout << "[Scanner] Round state initialized: WAIT_FIGHT_LOGO at frame " << impl->round_start_frame
             << " (round_index=" << impl->round_index << ")" << endl;

        return true;
    }

    // Helper: Detect all anchors in a frame
    static bool detect_all_anchors(ScannerImpl *impl, const Mat &frame, int &top_y, int &bottom_y, int &timer_x, double &upper_conf, double &lower_conf)
    {
        if (!impl->calibration)
        {
            impl->calibration = make_unique<Calibration>(impl->template_pack_path, impl->config.calib_config);
        }

        if (!impl->calibration->load_templates())
        {
            g_last_error = "Failed to load calibration anchor templates";
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        CalibrationAnchorResult upper_result = impl->calibration->calibrate_upper(frame);
        if (!upper_result.upper_success)
        {
            g_last_error = "E_CALIB_UPPER_FAILED: " + upper_result.error_message;
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        CalibrationAnchorResult lower_result = impl->calibration->calibrate_lower(frame);
        if (!lower_result.lower_success)
        {
            g_last_error = "E_CALIB_LOWER_FAILED: " + lower_result.error_message;
            cout << "[Scanner] Error: " << g_last_error << endl;
            return false;
        }

        top_y = upper_result.top_y_offset;
        bottom_y = lower_result.bottom_y_offset;
        upper_conf = upper_result.upper_confidence;
        lower_conf = lower_result.lower_confidence;

        return true;
    }

    // Helper: Detect character names
    static bool detect_char_names(ScannerImpl *impl, const Mat &frame, int top_y, string &char_p1, string &char_p2, double &conf_p1, double &conf_p2)
    {
        impl->load_char_name_templates();
        if (impl->char_templates.empty())
        {
            return false;
        }

        // P1: left side
        int anchor_x = hud_offset::TIMER_TOP_X;
        int anchor_y = hud_offset::TIMER_TOP_Y + top_y;
        int char_p1_x_start = std::max(0, anchor_x + hud_offset::CHAR_NAME_P1_X);
        int char_p1_y_start = std::max(0, anchor_y + hud_offset::CHAR_NAME_Y);
        int char_p1_y_end = std::min(frame.rows, char_p1_y_start + 20);

        // P2: right side (right-aligned)
        int char_p2_y_start = char_p1_y_start;
        int char_p2_y_end = char_p1_y_end;

        string best_p2_name;
        double best_p2_conf = 0.0;

        for (const auto &ctmpl : impl->char_templates)
        {
            Mat gray_tmpl;
            if (ctmpl.template_img.channels() == 3)
                cvtColor(ctmpl.template_img, gray_tmpl, COLOR_BGR2GRAY);
            else
                gray_tmpl = ctmpl.template_img.clone();

            // Use template width (scaled to ROI height) for dynamic ROI width
            // ROI must be at least as wide as the template to allow matching
            int tmpl_w = gray_tmpl.cols;
            int tmpl_h = gray_tmpl.rows;
            int roi_h = char_p1_y_end - char_p1_y_start;
            double scale = static_cast<double>(roi_h) / static_cast<double>(tmpl_h);
            int scaled_tmpl_w = static_cast<int>(tmpl_w * scale);

            // ROI width: 192px for positioning slack, but verify match location
            // is at the expected edge so short templates (e.g. "ed") cannot
            // match within longer text (e.g. "ken")
            int roi_w = 192;

            // P1: ROI width covers template width with slack for positioning
            int char_p1_x_end = std::min(frame.cols, char_p1_x_start + roi_w);

            // P1
            Mat roi_p1 = frame.rowRange(char_p1_y_start, char_p1_y_end).colRange(char_p1_x_start, char_p1_x_end);
            if (!roi_p1.empty())
            {
                Mat gray_roi_p1;
                if (roi_p1.channels() == 3)
                    cvtColor(roi_p1, gray_roi_p1, COLOR_BGR2GRAY);
                else
                    gray_roi_p1 = roi_p1.clone();

                Mat resized_tmpl;
                resize(gray_tmpl, resized_tmpl, Size(), scale, scale, INTER_AREA);

                if (resized_tmpl.cols <= gray_roi_p1.cols && resized_tmpl.rows <= gray_roi_p1.rows)
                {
                    Mat result;
                    matchTemplate(gray_roi_p1, resized_tmpl, result, TM_CCOEFF_NORMED);
                    double min_val, max_val;
                    Point min_loc, max_loc;
                    minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

                    // P1: match must be at the left edge (within 5px tolerance)
                    // so short templates cannot match within longer text
                    int match_x = max_loc.x;
                    int expected_x = 0;
                    if (std::abs(match_x - expected_x) <= 5 &&
                        max_val > conf_p1 && max_val > impl->config.char_name_confidence_threshold)
                    {
                        conf_p1 = max_val;
                        char_p1 = ctmpl.name;
                        impl->char_name_match_x_p1 = char_p1_x_start + match_x;
                    }
                }
            }

            // P2: right-aligned (anchor_x + CHAR_NAME_P2_RIGHT を右端基準にする)
            // 右端揃えなので、テンプレート幅で右端からROIを取る
            int p2_x_end = anchor_x + hud_offset::CHAR_NAME_P2_RIGHT;
            int p2_x_start = std::max(0, p2_x_end - roi_w);

            Mat roi_p2 = frame.rowRange(char_p2_y_start, char_p2_y_end).colRange(p2_x_start, p2_x_end);
            if (!roi_p2.empty())
            {
                Mat gray_roi_p2;
                if (roi_p2.channels() == 3)
                    cvtColor(roi_p2, gray_roi_p2, COLOR_BGR2GRAY);
                else
                    gray_roi_p2 = roi_p2.clone();

                Mat resized_tmpl;
                resize(gray_tmpl, resized_tmpl, Size(), scale, scale, INTER_AREA);

                if (resized_tmpl.cols <= gray_roi_p2.cols && resized_tmpl.rows <= gray_roi_p2.rows)
                {
                    Mat result;
                    matchTemplate(gray_roi_p2, resized_tmpl, result, TM_CCOEFF_NORMED);
                    double min_val, max_val;
                    Point min_loc, max_loc;
                    minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

                    if (max_val > best_p2_conf && max_val > impl->config.char_name_confidence_threshold)
                    {
                        best_p2_conf = max_val;
                        best_p2_name = ctmpl.name;
                        impl->char_name_match_x_p2 = p2_x_start + max_loc.x;
                    }
                }
            }
        }

        if (!best_p2_name.empty())
        {
            char_p2 = best_p2_name;
            conf_p2 = best_p2_conf;
        }

        return !char_p1.empty() && !char_p2.empty();
    }

    // Helper: Detect control types
    static bool detect_control_types(ScannerImpl *impl, const Mat &frame, int top_y, string &ctrl_p1, string &ctrl_p2, double &conf_p1, double &conf_p2)
    {
        if (!impl->input_tracker_initialized || !impl->input_tracker)
        {
            return false;
        }

        // Ensure control icon locations are set
        int anchor_x = hud_offset::TIMER_TOP_X;
        int anchor_y = top_y;
        impl->ctrl_icon_loc_p1 = cv::Point(anchor_x + hud_offset::CTRL_ICON_P1_X, anchor_y + hud_offset::CTRL_ICON_Y);
        impl->ctrl_icon_loc_p2 = cv::Point(anchor_x + hud_offset::CTRL_ICON_P2_X, anchor_y + hud_offset::CTRL_ICON_Y);
        impl->input_tracker->set_anchor_position(cv::Point(anchor_x, anchor_y));
        impl->input_tracker->set_control_icon_offset("P1", hud_offset::CTRL_ICON_P1_X, hud_offset::CTRL_ICON_Y);
        impl->input_tracker->set_control_icon_offset("P2", hud_offset::CTRL_ICON_P2_X, hud_offset::CTRL_ICON_Y);

        auto ctrl1 = impl->input_tracker->resolve_control_type(frame, impl->config.control_type_confidence_threshold, "P1", impl->ctrl_icon_loc_p1);
        auto ctrl2 = impl->input_tracker->resolve_control_type(frame, impl->config.control_type_confidence_threshold, "P2", impl->ctrl_icon_loc_p2);

        if (!ctrl1.control_type.empty() && ctrl1.confidence > conf_p1)
        {
            conf_p1 = ctrl1.confidence;
            ctrl_p1 = ctrl1.control_type;
        }
        if (!ctrl2.control_type.empty() && ctrl2.confidence > conf_p2)
        {
            conf_p2 = ctrl2.confidence;
            ctrl_p2 = ctrl2.control_type;
        }

        return !ctrl_p1.empty() && !ctrl_p2.empty();
    }

    // Helper: Check quality gates
    static bool check_quality_gates(ScannerImpl *impl, double upper_conf, double lower_conf, double char_conf_p1, double char_conf_p2, double ctrl_conf_p1, double ctrl_conf_p2)
    {
        bool ok = true;
        if (upper_conf < impl->config.anchor_confidence_threshold)
        {
            impl->calib_notes.push_back("[Scanner] Quality gate failed: upper_conf=" + to_string(upper_conf) + " < " + to_string(impl->config.anchor_confidence_threshold));
            ok = false;
        }
        if (lower_conf < impl->config.anchor_confidence_threshold)
        {
            impl->calib_notes.push_back("[Scanner] Quality gate failed: lower_conf=" + to_string(lower_conf) + " < " + to_string(impl->config.anchor_confidence_threshold));
            ok = false;
        }
        // Character names and control types are best-effort - not required for calibration
        if (char_conf_p1 < impl->config.char_name_confidence_threshold)
        {
            impl->calib_notes.push_back("[Scanner] Info: char_conf_p1=" + to_string(char_conf_p1) + " below threshold, using best available");
        }
        if (char_conf_p2 < impl->config.char_name_confidence_threshold)
        {
            impl->calib_notes.push_back("[Scanner] Info: char_conf_p2=" + to_string(char_conf_p2) + " below threshold, using best available");
        }
        if (ctrl_conf_p1 < impl->config.control_type_confidence_threshold)
        {
            impl->calib_notes.push_back("[Scanner] Info: ctrl_conf_p1=" + to_string(ctrl_conf_p1) + " below threshold, using best available");
        }
        if (ctrl_conf_p2 < impl->config.control_type_confidence_threshold)
        {
            impl->calib_notes.push_back("[Scanner] Info: ctrl_conf_p2=" + to_string(ctrl_conf_p2) + " below threshold, using best available");
        }
        return ok;
    }

    // Forward declarations for helper functions used in calibration loop
    static void save_roi_image(const Mat &normalized, const string &out_dir,
                               const string &type, const string &player, int frame_number,
                               int x, int y, int w, int h);
    static void save_char_name_roi_image(const Mat &normalized, const string &out_dir,
                                         const string &player, int frame_number,
                                         int x, int y, int w, int h);

    // Helper: save a single ROI image with bounds check
    static void save_roi_image(const Mat &normalized, const string &out_dir,
                               const string &type, const string &player, int frame_number,
                               int x, int y, int w, int h)
    {
        Rect roi(x, y, w, h);
        if (roi.x >= 0 && roi.y >= 0 &&
            roi.x + roi.width <= normalized.cols &&
            roi.y + roi.height <= normalized.rows)
        {
            string path = out_dir + "\\" + type + "_" + player + "_f" + to_string(frame_number) + ".png";
            imwrite(path, normalized(roi));
        }
    }

    // Helper: save character name ROI image with bounds check
    static void save_char_name_roi_image(const Mat &normalized, const string &out_dir,
                                         const string &player, int frame_number,
                                         int x, int y, int w, int h)
    {
        Rect roi(x, y, w, h);
        if (roi.x >= 0 && roi.y >= 0 &&
            roi.x + roi.width <= normalized.cols &&
            roi.y + roi.height <= normalized.rows)
        {
            string path = out_dir + "\\char_name_" + player + "_f" + to_string(frame_number) + ".png";
            imwrite(path, normalized(roi));
        }
    }

    // Helper: Run calibration loop
    static bool run_calibration_loop(ScannerImpl *impl)
    {
        cout << "[Scanner] Starting calibration ..." << endl;

        // Initialize input tracker before calibration (needed for control type detection)
        if (!impl->input_tracker_initialized)
        {
            impl->input_tracker = make_unique<InputTracker>();
            impl->input_tracker->set_template_pack_path(impl->template_pack_path);
            impl->input_tracker->rows_visible = impl->config.rows_visible;
            impl->input_tracker->input_glyph_threshold = impl->config.threshold_input_glyph;
            impl->input_tracker->init_templates();
            impl->input_tracker_initialized = true;
            cout << "[Scanner] Input tracker initialized for calibration" << endl;
        }

        Mat frame = impl->first_frame.clone();
        int stable_frame = -1;

#ifdef SCANNER_DEBUG
        string out_dir;
        if (impl->debug_save_roi)
        {
            const char *temp_env = getenv("TEMP");
            string temp_dir = temp_env ? temp_env : "C:\\Temp";
            out_dir = temp_dir + "\\st6-trainer";
            namespace fs = std::filesystem;
            fs::create_directories(out_dir);

            cout << "[Debug] Saved character name ROI images to " << out_dir << endl;
        }
#endif

        for (int i = 0; i < 81; i++)
        {
            if (i > 0)
            {
                if (!impl->cap.read(frame) || frame.empty())
                {
                    break;
                }
                impl->current_frame++;
            }

            // Reset match positions for this frame
            impl->char_name_match_x_p1 = 0;
            impl->char_name_match_x_p2 = 0;

            // Detect all items in parallel
            int top_y = 0, bottom_y = 0;
            double upper_conf = 0.0, lower_conf = 0.0;
            string char_p1, char_p2;
            string ctrl_p1, ctrl_p2;
            double char_conf_p1 = 0.0, char_conf_p2 = 0.0;
            double ctrl_conf_p1 = 0.0, ctrl_conf_p2 = 0.0;

            int timer_x = 0;
            bool anchors_ok = detect_all_anchors(impl, frame, top_y, bottom_y, timer_x, upper_conf, lower_conf);
            bool chars_ok = detect_char_names(impl, frame, top_y, char_p1, char_p2, char_conf_p1, char_conf_p2);
            bool ctrls_ok = detect_control_types(impl, frame, top_y, ctrl_p1, ctrl_p2, ctrl_conf_p1, ctrl_conf_p2);

#ifdef SCANNER_DEBUG
            // Debug: Save character name ROI images during calibration
            if (impl->debug_save_roi)
            {
                int frame_number = impl->current_frame;

                // P1 character name ROI - use exact match position and template's actual size
                int char_p1_x_start = impl->char_name_match_x_p1;
                int char_p1_y_start = std::max(0, hud_offset::TIMER_TOP_Y + top_y + hud_offset::CHAR_NAME_Y);
                int char_name_w_p1 = 192;
                int char_name_h_p1 = 20;
                for (const auto &ctmpl : impl->char_templates)
                {
                    if (ctmpl.name == char_p1)
                    {
                        char_name_w_p1 = ctmpl.template_img.cols;
                        char_name_h_p1 = ctmpl.template_img.rows;
                        break;
                    }
                }

                save_char_name_roi_image(frame, out_dir, "p1", frame_number,
                                         char_p1_x_start, char_p1_y_start, char_name_w_p1, char_name_h_p1);

                // P2 character name ROI (right-aligned) - use exact match position and template's actual size
                int char_p2_x_start = impl->char_name_match_x_p2;
                int char_p2_y_start = char_p1_y_start;
                int char_name_w_p2 = 192;
                int char_name_h_p2 = 20;
                for (const auto &ctmpl : impl->char_templates)
                {
                    if (ctmpl.name == char_p2)
                    {
                        char_name_w_p2 = ctmpl.template_img.cols;
                        char_name_h_p2 = ctmpl.template_img.rows;
                        break;
                    }
                }

                save_char_name_roi_image(frame, out_dir, "p2", frame_number,
                                         char_p2_x_start, char_p2_y_start, char_name_w_p2, char_name_h_p2);
            }
#endif

            if (anchors_ok)
            {
                if (check_quality_gates(impl, upper_conf, lower_conf, char_conf_p1, char_conf_p2, ctrl_conf_p1, ctrl_conf_p2))
                {
                    // All quality gates passed - stable frame found
                    stable_frame = impl->current_frame;
                    impl->top_y_offset = top_y;
                    impl->bottom_y_offset = bottom_y;
                    impl->upper_confidence = upper_conf;
                    impl->lower_confidence = lower_conf;
                    impl->detected_char_p1 = char_p1;
                    impl->detected_char_p2 = char_p2;
                    impl->pending_control_type_p1 = ctrl_p1;
                    impl->pending_control_type_p2 = ctrl_p2;
                    impl->character_names_detected = true;

                    cout << "[Scanner] Calibration stable at frame " << stable_frame << endl;
                    cout << "[Scanner]   top_y_offset=" << top_y << " bottom_y_offset=" << bottom_y << endl;
                    cout << "[Scanner]   char_p1=" << char_p1 << " (conf=" << char_conf_p1 << ") char_p2=" << char_p2 << " (conf=" << char_conf_p2 << ")" << endl;
                    cout << "[Scanner]   ctrl_p1=" << ctrl_p1 << " (conf=" << ctrl_conf_p1 << ") ctrl_p2=" << ctrl_p2 << " (conf=" << ctrl_conf_p2 << ")" << endl;
                    break;
                }
            }

            // Track best values
            if (char_conf_p1 > impl->best_char_conf_p1)
            {
                impl->best_char_conf_p1 = char_conf_p1;
                impl->pending_char_p1 = char_p1;
            }
            if (char_conf_p2 > impl->best_char_conf_p2)
            {
                impl->best_char_conf_p2 = char_conf_p2;
                impl->pending_char_p2 = char_p2;
            }
            if (ctrl_conf_p1 > impl->best_ctrl_conf_p1)
            {
                impl->best_ctrl_conf_p1 = ctrl_conf_p1;
                impl->pending_control_type_p1 = ctrl_p1;
            }
            if (ctrl_conf_p2 > impl->best_ctrl_conf_p2)
            {
                impl->best_ctrl_conf_p2 = ctrl_conf_p2;
                impl->pending_control_type_p2 = ctrl_p2;
            }
        }

        if (stable_frame < 0)
        {
            // Use best values if available
            if (!impl->pending_char_p1.empty() && !impl->pending_char_p2.empty() &&
                !impl->pending_control_type_p1.empty() && !impl->pending_control_type_p2.empty())
            {
                cout << "[Scanner] Calibration: using best values after 100 frames" << endl;
                impl->detected_char_p1 = impl->pending_char_p1;
                impl->detected_char_p2 = impl->pending_char_p2;
                impl->character_names_detected = true;
            }
            else if (!impl->pending_char_p1.empty() || !impl->pending_char_p2.empty())
            {
                // Partial char detection - still proceed
                cout << "[Scanner] Calibration: partial char detection after 100 frames" << endl;
                if (!impl->pending_char_p1.empty())
                    impl->detected_char_p1 = impl->pending_char_p1;
                if (!impl->pending_char_p2.empty())
                    impl->detected_char_p2 = impl->pending_char_p2;
                impl->character_names_detected = true;
            }
            else
            {
                g_last_error = "Calibration failed: could not meet quality gates within 100 frames";
                cout << "[Scanner] Error: " << g_last_error << endl;
                return false;
            }
        }

        // Set control types in input tracker
        if (!impl->pending_control_type_p1.empty())
        {
            impl->input_tracker->set_control_type("P1", impl->pending_control_type_p1);
        }
        if (!impl->pending_control_type_p2.empty())
        {
            impl->input_tracker->set_control_type("P2", impl->pending_control_type_p2);
        }

        // Populate calibration result
        // top_y_offset / bottom_y_offset are already offsets relative to the
        // canonical HUD anchors (TIMER_TOP_Y / SA_GAUGE_Y), so the adjustment
        // is the offset itself (down for the timer, up for the SA gauge).
        impl->current_calibration_result.timer_calibration_adjustment_y = std::max(0, impl->top_y_offset);
        impl->current_calibration_result.sa_calibration_adjustment_y = std::max(0, hud_offset::SA_GAUGE_Y - impl->bottom_y_offset);
        snprintf(impl->current_calibration_result.detected_char_p1, sizeof(impl->current_calibration_result.detected_char_p1), "%s", impl->detected_char_p1.c_str());
        snprintf(impl->current_calibration_result.detected_char_p2, sizeof(impl->current_calibration_result.detected_char_p2), "%s", impl->detected_char_p2.c_str());
        snprintf(impl->current_calibration_result.detected_control_type_p1, sizeof(impl->current_calibration_result.detected_control_type_p1), "%s", impl->pending_control_type_p1.c_str());
        snprintf(impl->current_calibration_result.detected_control_type_p2, sizeof(impl->current_calibration_result.detected_control_type_p2), "%s", impl->pending_control_type_p2.c_str());
        impl->current_calibration_result.timer_base_y = hud_offset::TIMER_TOP_Y + impl->current_calibration_result.timer_calibration_adjustment_y;
        impl->current_calibration_result.sa_base_y = hud_offset::SA_GAUGE_Y - impl->current_calibration_result.sa_calibration_adjustment_y;
        impl->current_calibration_result.calibration_done = 1;
        impl->current_calibration_result.round_start_frame = impl->round_start_frame;

        impl->calibration_done = true;

        // Load templates needed for detection
        impl->load_char_name_templates();
        impl->load_round_logo_templates();

        // Initialize input tracker with calibrated anchor
        if (!impl->input_tracker_initialized)
        {
            impl->input_tracker = make_unique<InputTracker>();
            impl->input_tracker->set_template_pack_path(impl->template_pack_path);
            impl->input_tracker->rows_visible = impl->config.rows_visible;
            impl->input_tracker->input_glyph_threshold = impl->config.threshold_input_glyph;
            impl->input_tracker->init_templates();
            impl->input_tracker_initialized = true;
        }

        // Initialize gauge detectors (SA, HP, Drive)
        if (!impl->gauge_detectors_initialized)
        {
            // SA Gauge Detector
            impl->sa_gauge_detector = make_unique<SaGaugeDetector>();
            SaGaugeConfig sa_cfg;
            sa_cfg.sa_hsv_min_p1 = Scalar(100, 50, 50);
            sa_cfg.sa_hsv_max_p1 = Scalar(130, 255, 255);
            sa_cfg.sa_hsv_min_p2 = Scalar(35, 80, 80);
            sa_cfg.sa_hsv_max_p2 = Scalar(70, 255, 255);
            sa_cfg.occluded_threshold = impl->config.gauge_occluded_threshold;
            sa_cfg.min_confidence = 0.3;
            impl->sa_gauge_detector->set_config(sa_cfg);
            bool sa_ok = impl->sa_gauge_detector->initialize(impl->template_pack_path);
            if (!sa_ok)
                cerr << "[Scanner] Warning: SA number templates not loaded" << endl;

            // HP Gauge Detector
            impl->hp_gauge_detector = make_unique<HpGaugeDetector>();
            HpGaugeConfig hp_cfg;
            hp_cfg.bar_threshold = 100;
            hp_cfg.min_confidence = 0.3;
            impl->hp_gauge_detector->set_config(hp_cfg);
            bool hp_ok = impl->hp_gauge_detector->initialize(impl->template_pack_path);

            // Drive Gauge Detector
            impl->drive_gauge_detector = make_unique<DriveGaugeDetector>();
            DriveGaugeConfig dg_cfg;
            dg_cfg.gauge_hsv_min = Scalar(30, 60, 60);
            dg_cfg.gauge_hsv_max = Scalar(75, 255, 255);
            dg_cfg.drive_hsv_min_orange = Scalar(10, 100, 100);
            dg_cfg.drive_hsv_max_orange = Scalar(25, 255, 255);
            dg_cfg.burnout_frame_threshold = 50.0;
            dg_cfg.min_confidence = 0.3;
            dg_cfg.smoothing_frames = 3;
            dg_cfg.gauge_width = 337;
            dg_cfg.gauge_height = 22;
            dg_cfg.binarize_threshold = 100;
            dg_cfg.frame_thickness = 2;
            dg_cfg.min_contour_area = 50.0;
            dg_cfg.occluded_threshold = 10;
            dg_cfg.low_drive_threshold_blocks = 2;
            dg_cfg.blink_detect_frames = 5;
            dg_cfg.blink_brightness_threshold = 30.0;
            dg_cfg.burnout_template_threshold = 0.30;
            impl->drive_gauge_detector->set_config(dg_cfg);
            bool drive_ok = impl->drive_gauge_detector->initialize(impl->template_pack_path);

            if (hp_ok && drive_ok)
            {
                impl->gauge_detectors_initialized = true;
                cout << "[Scanner] Gauge detectors (SA/HP/Drive) initialized" << endl;
            }
            else
            {
                cout << "[Scanner] Gauge detector initialization failed" << endl;
            }
        }

        // Initialize frame meter detector
        if (!impl->frame_meter_detector_initialized)
        {
            impl->frame_meter_detector = make_unique<FrameMeterDetector>();
            FrameMeterConfig fmc;
            fmc.latch_frames = impl->config.fm_latch_frames;
            fmc.threshold = impl->config.threshold_frame_meter;
            fmc.roi_y_start = hud_offset::FRAME_METER_Y;
            fmc.roi_y_end = hud_offset::FRAME_METER_Y + 32;
            impl->frame_meter_detector->set_config(fmc);
            impl->frame_meter_detector->set_template_pack_path(impl->template_pack_path);
            impl->frame_meter_detector->init_templates();
            impl->frame_meter_detector_initialized = true;
        }

        cout << "[Scanner] Calibration complete: timer_base_y=" << impl->current_calibration_result.timer_base_y
             << " sa_base_y=" << impl->current_calibration_result.sa_base_y
             << " (timer_adj=" << impl->current_calibration_result.timer_calibration_adjustment_y
             << ", sa_adj=" << impl->current_calibration_result.sa_calibration_adjustment_y
             << ", top_y_offset=" << impl->top_y_offset
             << ", bottom_y_offset=" << impl->bottom_y_offset << ")" << endl;

        return true;
    }

    // Helper: Update round state (logo detection only)
    static bool update_round_state_lightweight(ScannerImpl *impl, const Mat &frame)
    {
        if (impl->current_round_state == ScannerImpl::RoundState::MATCH_ENDED)
        {
            return false;
        }

        if (!impl->round_logo_templates_loaded)
        {
            impl->load_round_logo_templates();
        }

        if (!impl->round_initialized)
        {
            impl->prev_hp_p1 = 1.0;
            impl->prev_hp_p2 = 1.0;
            impl->round_initialized = true;
            impl->last_reset_frame = impl->current_frame;
            impl->current_round_state = ScannerImpl::RoundState::WAIT_FIGHT_LOGO;
            return false;
        }

        int frames_since_reset = impl->current_frame - impl->last_reset_frame;
        bool min_interval_passed = (frames_since_reset >= impl->config.round_timer_gap_frames);

        switch (impl->current_round_state)
        {
        case ScannerImpl::RoundState::WAIT_FIGHT_LOGO:
        {
            double fight_conf = impl->detect_fight_logo(frame, 529, 370);
            if (fight_conf > 0.60 && min_interval_passed)
            {
                impl->round_index++;
                impl->last_reset_frame = impl->current_frame;
                impl->current_round_state = ScannerImpl::RoundState::IN_BATTLE;
                if (impl->sa_gauge_detector)
                    impl->sa_gauge_detector->reset();
                cout << "[Scanner] Fight logo detected at frame " << impl->current_frame
                     << " (round " << impl->round_index << " started)" << endl;
                return true; // Round started
            }
            break;
        }

        case ScannerImpl::RoundState::IN_BATTLE:
        {
            string round_end_logo = impl->detect_round_end_logo(frame);
            if (!round_end_logo.empty() && min_interval_passed)
            {
                impl->current_round_state = ScannerImpl::RoundState::WAIT_NEXT_OR_END;
                impl->last_reset_frame = impl->current_frame;
                cout << "[Scanner] Round end logo detected: " << round_end_logo
                     << " at frame " << impl->current_frame
                     << " (round " << impl->round_index << " ended)" << endl;
            }
            break;
        }

        case ScannerImpl::RoundState::WAIT_NEXT_OR_END:
        {
            string round_logo = impl->detect_round_number_logo(frame);
            if (!round_logo.empty() && min_interval_passed)
            {
                impl->current_round_state = ScannerImpl::RoundState::WAIT_FIGHT_LOGO;
                cout << "[Scanner] Next round logo detected: " << round_logo
                     << " at frame " << impl->current_frame
                     << " -> waiting for fight (round " << impl->round_index + 1 << ")" << endl;
            }
            else
            {
                double wins_conf = impl->detect_wins_logo(frame, 720, 906);
                if (wins_conf > 0.60 && min_interval_passed)
                {
                    impl->current_round_state = ScannerImpl::RoundState::MATCH_ENDED;
                    impl->match_ended = true;
                    cout << "[Scanner] Wins logo detected at frame " << impl->current_frame
                         << " -> match ended" << endl;
                }
            }
            break;
        }

        case ScannerImpl::RoundState::MATCH_ENDED:
        {
            break;
        }
        }
        return false;
    }

    // Helper: Full analysis for battle frames
    static void analyze_battle_frame(ScannerImpl *impl, const Mat &frame, FrameTelemetryNew *tel, InputEventNew *inp, MoveEventNew *mov)
    {
        // Normalize
        NormalizationResult norm_result = impl->normalizer->normalize(frame);
        if (!norm_result.success)
        {
            return;
        }

        if (norm_result.normalized_frame.empty())
        {
            return;
        }

#ifdef SCANNER_DEBUG
        // Debug: Save gauge ROI images using actual detection values (same as detectors use)
        // Every 60 frames only (to avoid saving every frame)
        if (impl->debug_save_roi && impl->current_frame % 60 == 0)
        {
            const char *temp_env = getenv("TEMP");
            string temp_dir = temp_env ? temp_env : "C:\\Temp";
            string out_dir = temp_dir + "\\st6-trainer";
            namespace fs = std::filesystem;
            fs::create_directories(out_dir);

            int top_y = impl->top_y_offset;
            int bottom_y = impl->bottom_y_offset;
            int frame_number = impl->current_frame;

            int hp_y = hud_offset::TIMER_TOP_Y + top_y + hud_offset::HP_GAUGE_Y;
            int p1_x = hud_offset::TIMER_TOP_X + hud_offset::HP_GAUGE_P1;
            int p2_x = hud_offset::TIMER_TOP_X + hud_offset::HP_GAUGE_P2;
            if (impl->gauge_detectors_initialized && impl->hp_gauge_detector)
            {
                cv::Size p1_hp_size = impl->hp_gauge_detector->get_p1_gauge_size();
                cv::Size p2_hp_size = impl->hp_gauge_detector->get_p2_gauge_size();
                save_roi_image(norm_result.normalized_frame, out_dir, "hp", "p1", frame_number,
                               p1_x, hp_y, p1_hp_size.width, p1_hp_size.height);
                save_roi_image(norm_result.normalized_frame, out_dir, "hp", "p2", frame_number,
                               p2_x, hp_y, p2_hp_size.width, p2_hp_size.height);
            }

            // Drive gauge ROI (same as DriveGaugeDetector::detect)
            int drive_y = hud_offset::TIMER_TOP_Y + top_y + hud_offset::DRIVE_GAUGE_Y;
            int p1_drive_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P1;
            int p2_drive_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P2;
            int drive_w = impl->gauge_detectors_initialized ? impl->drive_gauge_detector->get_gauge_width() : 337;
            int drive_h = impl->gauge_detectors_initialized ? impl->drive_gauge_detector->get_gauge_height() : 22;
            save_roi_image(norm_result.normalized_frame, out_dir, "dg", "p1", frame_number, p1_drive_x, drive_y, drive_w, drive_h);
            save_roi_image(norm_result.normalized_frame, out_dir, "dg", "p2", frame_number, p2_drive_x, drive_y, drive_w, drive_h);

            // SA gauge ROI (same coordinates and size as GaugeDetector::detect)
            int sa_y = bottom_y;
            save_roi_image(norm_result.normalized_frame, out_dir, "sa", "p1", frame_number,
                           SA_GAUGE_P1_X, sa_y, SA_GAUGE_WIDTH, SA_GAUGE_HEIGHT);
            save_roi_image(norm_result.normalized_frame, out_dir, "sa", "p2", frame_number,
                           SA_GAUGE_P2_X, sa_y, SA_GAUGE_WIDTH, SA_GAUGE_HEIGHT);

            // SA number ROI (same coordinates as SaGaugeDetector::detect)
            int sanum_y = bottom_y + (hud_offset::SA_NUMBER_Y - hud_offset::SA_GAUGE_Y);
            save_roi_image(norm_result.normalized_frame, out_dir, "sanum", "p1", frame_number,
                           SA_NUMBER_P1_X, sanum_y, SA_NUMBER_WIDTH, SA_NUMBER_HEIGHT);
            save_roi_image(norm_result.normalized_frame, out_dir, "sanum", "p2", frame_number,
                           SA_NUMBER_P2_X, sanum_y, SA_NUMBER_WIDTH, SA_NUMBER_HEIGHT);

            cout << "[Debug] Saved gauge ROI images to " << out_dir << " for frame " << frame_number << endl;
        }
#endif
        // Fill telemetry
        memset(tel, 0, sizeof(FrameTelemetryNew));
        tel->frame_number = impl->current_frame;
        tel->round_index = impl->round_index;

        // Use individual gauge detectors (SA, HP, Drive)
        if (impl->gauge_detectors_initialized && impl->sa_gauge_detector && impl->hp_gauge_detector && impl->drive_gauge_detector)
        {
            // Detect HP gauge
            HpGaugeReading hp_p1, hp_p2;
            impl->hp_gauge_detector->detect(norm_result.normalized_frame,
                                            impl->top_y_offset,
                                            hp_p1, hp_p2);

            // Detect Drive gauge
            DriveGaugeReading dg_p1, dg_p2;
            impl->drive_gauge_detector->detect(norm_result.normalized_frame,
                                               impl->top_y_offset,
                                               dg_p1, dg_p2);

            // Detect SA gauge
            SaGaugeReading sa_p1, sa_p2;
            impl->sa_gauge_detector->detect(norm_result.normalized_frame,
                                            impl->bottom_y_offset,
                                            sa_p1, sa_p2);

            // HP gauge values (0.0-1.0)
            tel->hp_p1 = hp_p1.value;
            tel->hp_p2 = hp_p2.value;

            // Drive gauge values (0.0-6.0)
            tel->drive_p1 = dg_p1.total_value;
            tel->drive_p2 = dg_p2.total_value;
            tel->burnout_p1 = dg_p1.burnout ? 1 : 0;
            tel->burnout_p2 = dg_p2.burnout ? 1 : 0;
            tel->drive_low_p1 = dg_p1.drive_low ? 1 : 0;
            tel->drive_low_p2 = dg_p2.drive_low ? 1 : 0;

            // Remaining time (seconds): timer starts at 99 at fight.png detection
            int elapsed_frames = impl->current_frame - impl->round_start_frame;
            int elapsed_seconds = elapsed_frames / 60;
            int remaining_time = 99 - elapsed_seconds;
            if (remaining_time < 0) remaining_time = 0;
            tel->remaining_time_sec = remaining_time;

            // SA gauge values (0-4, 4=CA)
            tel->sa_p1 = sa_p1.level;
            if (tel->sa_p1 < 0)
                tel->sa_p1 = 0;
            if (tel->sa_p1 > 4)
                tel->sa_p1 = 4;
            tel->sa_p2 = sa_p2.level;
            if (tel->sa_p2 < 0)
                tel->sa_p2 = 0;
            if (tel->sa_p2 > 4)
                tel->sa_p2 = 4;

            // SA gauge bar fill ratio (0.0-1.0)
            tel->sa_bar_p1 = sa_p1.value;
            tel->sa_bar_p2 = sa_p2.value;
        }
        else
        {
            tel->drive_p1 = 6.0;
            tel->sa_p1 = 0;
            tel->burnout_p1 = 0;
            tel->drive_low_p1 = 0;
            tel->drive_p2 = 6.0;
            tel->sa_p2 = 0;
            tel->burnout_p2 = 0;
            tel->drive_low_p2 = 0;
            tel->hp_p1 = 1.0;
            tel->hp_p2 = 1.0;
        }

        // Input detection
        memset(inp, 0, sizeof(InputEventNew));
        inp->frame_number = impl->current_frame;
        inp->player = 1; // Default to P1
        inp->direction = 0;
        inp->direction_held_frames = 0;
        inp->buttons_pressed = 0;
        inp->input_quality = 0.0f;
        inp->is_modern = 0;

        if (impl->input_tracker_initialized && impl->input_tracker)
        {
            InputSegment seg;
            bool got_segment = false;

            // P1
            for (int row = 0; row < impl->config.rows_visible && !got_segment; row++)
            {
                InputRow row_p1 = impl->input_tracker->read_input_row(frame, row, "P1");
                if (row_p1.valid && impl->input_tracker->build_segment(row_p1, seg))
                {
                    inp->player = 1;
                    inp->frame_number = seg.frame_start;
                    inp->direction = 0; // Would need to parse from seg.directions
                    inp->direction_held_frames = seg.hold_frames;
                    inp->buttons_pressed = 0; // Would need to parse from seg.buttons
                    inp->input_quality = 1.0f;
                    inp->is_modern = (impl->pending_control_type_p1 == "modern") ? 1 : 0;
                    got_segment = true;
                }
            }

            // P2
            if (!got_segment)
            {
                for (int row = 0; row < impl->config.rows_visible && !got_segment; row++)
                {
                    InputRow row_p2 = impl->input_tracker->read_input_row(frame, row, "P2");
                    if (row_p2.valid && impl->input_tracker->build_segment(row_p2, seg))
                    {
                        inp->player = 2;
                        inp->frame_number = seg.frame_start;
                        inp->direction = 0;
                        inp->direction_held_frames = seg.hold_frames;
                        inp->buttons_pressed = 0;
                        inp->input_quality = 1.0f;
                        inp->is_modern = (impl->pending_control_type_p2 == "modern") ? 1 : 0;
                        got_segment = true;
                    }
                }
            }
        }

        // Frame meter detection
        memset(mov, 0, sizeof(MoveEventNew));
        mov->frame_number = impl->current_frame;
        mov->player = 1;
        mov->startup_frames = 0;
        mov->active_frames = 0;
        mov->recovery_frames = 0;
        mov->advantage_on_block = 0;
        mov->advantage_on_hit = 0;
        mov->move_type = 0;
        mov->confidence = 0.0f;

        if (impl->frame_meter_detector_initialized && impl->frame_meter_detector)
        {
            FrameMeterReading fm = impl->frame_meter_detector->detect(norm_result.normalized_frame, impl->current_frame);
            if (fm.detected)
            {
                mov->startup_frames = fm.startup_frames;
                mov->active_frames = fm.active_frames;
                mov->recovery_frames = fm.recovery_frames;
                mov->advantage_on_block = fm.advantage;
                mov->advantage_on_hit = fm.advantage;
                mov->move_type = 1; // Special
                mov->confidence = fm.confidence;
                tel->frame_meter_detected = 1;
            }
        }
    }

    // Helper: Compute round result
    static void compute_round_result(ScannerImpl *impl, const string &end_reason_logo)
    {
        memset(&impl->current_round_result, 0, sizeof(RoundResult));
        impl->current_round_result.round_index = impl->round_index;
        impl->current_round_result.final_hp_p1 = impl->prev_hp_p1;
        impl->current_round_result.final_hp_p2 = impl->prev_hp_p2;
        impl->current_round_result.round_start_frame = impl->last_reset_frame;
        impl->current_round_result.round_end_frame = impl->current_frame;
        impl->current_round_result.round_duration_frames = impl->current_frame - impl->last_reset_frame;

        if (end_reason_logo == "ko")
        {
            impl->current_round_result.end_reason = 0; // KO
            // Winner is the one with HP > 0
            if (impl->prev_hp_p1 > impl->prev_hp_p2)
            {
                impl->current_round_result.winner = 1;
            }
            else
            {
                impl->current_round_result.winner = 2;
            }
        }
        else if (end_reason_logo == "time_over")
        {
            impl->current_round_result.end_reason = 1; // Time Over
            if (impl->prev_hp_p1 > impl->prev_hp_p2)
            {
                impl->current_round_result.winner = 1;
            }
            else if (impl->prev_hp_p2 > impl->prev_hp_p1)
            {
                impl->current_round_result.winner = 2;
            }
            else
            {
                impl->current_round_result.winner = 0; // Draw
            }
        }
    }

    // Helper: Compute match result
    static void compute_match_result(ScannerImpl *impl)
    {
        memset(&impl->current_match_result, 0, sizeof(MatchResult));
        // Determine match format from total rounds
        impl->current_match_result.match_format = 3; // Default BO3
        impl->current_match_result.total_rounds = impl->round_index;

        // Count wins from round results (simplified)
        int p1_wins = 0, p2_wins = 0;
        // This would need to track round results - simplified for now
        impl->current_match_result.p1_wins = p1_wins;
        impl->current_match_result.p2_wins = p2_wins;
        impl->current_match_result.match_winner = (p1_wins > p2_wins) ? 1 : 2;
    }

    // ===== New API Functions =====

    SCANNER_API ScannerHandle scanner_open(const char *video_path, const ScanConfig *config)
    {
        try
        {
            if (!video_path)
            {
                g_last_error = "video_path is null";
                return nullptr;
            }

            auto *impl = new ScannerImpl();

            // Parse config JSON if provided
            if (config && config->config_json)
            {
                impl->parse_config_json(config->config_json);
            }

            // Copy max_frames from config
            if (config)
            {
                impl->config.max_frames = config->max_frames;
            }

            if (!impl->open_video(video_path, config))
            {
                g_last_error = impl->last_error;
                delete impl;
                return nullptr;
            }

            // Find fight.png and seek to it
            if (!find_fight_frame(impl))
            {
                g_last_error = impl->last_error;
                delete impl;
                return nullptr;
            }

            return impl;
        }
        catch (const std::exception &e)
        {
            g_last_error = std::string("Exception in scanner_open: ") + e.what();
            return nullptr;
        }
        catch (...)
        {
            g_last_error = "Unknown exception in scanner_open";
            return nullptr;
        }
    }

    SCANNER_API int scanner_get_total_frames(ScannerHandle h)
    {
        if (!h)
        {
            g_last_error = "Invalid handle";
            return -1;
        }
        auto *impl = static_cast<ScannerImpl *>(h);
        return impl->total_frames;
    }

    SCANNER_API void scanner_close(ScannerHandle h)
    {
        if (h)
        {
            auto *impl = static_cast<ScannerImpl *>(h);
            delete impl;
        }
    }

    // Helper: common setup for ROI debug functions
    SCANNER_API int scanner_scan(ScannerHandle h, const ScanHandlers *handlers)
    {
        try
        {
            if (!h || !handlers)
            {
                g_last_error = "Invalid handle or handlers";
                return -1;
            }

            auto *impl = static_cast<ScannerImpl *>(h);
            impl->scan_handlers = const_cast<ScanHandlers *>(handlers);
            impl->scan_ctx = handlers->ctx;

            Mat frame;
            FrameTelemetryNew tel;
            InputEventNew inp;
            MoveEventNew mov;

            // Main loop: finite guarantee via total_frames
            // Start from current position (already seeked to fight frame by scanner_open)
            int start_frame = impl->current_frame;
            int max_frame = impl->total_frames;
            if (impl->config.max_frames > 0)
            {
                max_frame = std::min(start_frame + impl->config.max_frames, impl->total_frames);
            }
            cout << "[Scanner] scanner_scan starting from frame " << start_frame << " to " << max_frame << " of " << impl->total_frames << endl;
            for (int frame_idx = start_frame; frame_idx < max_frame; frame_idx++)
            {
                if (!impl->cap.read(frame) || frame.empty())
                {
                    cout << "[Scanner] End of video at frame " << frame_idx << endl;
                    break;
                }

                impl->current_frame = frame_idx;

                if (impl->skip_black_frame(frame))
                {
                    continue;
                }

                // State machine
                switch (impl->current_round_state)
                {
                case ScannerImpl::RoundState::WAIT_FIGHT_LOGO:
                {
                    // Run calibration on first round
                    if (impl->round_index == 1 && !impl->calibration_done)
                    {
                        if (!run_calibration_loop(impl))
                        {
                            if (impl->scan_handlers && impl->scan_handlers->on_error)
                            {
                                impl->scan_handlers->on_error(g_last_error.c_str(), impl->scan_ctx);
                            }
                            return -1;
                        }
                        // After calibration, we're already at the fight frame - transition to IN_BATTLE
                        // last_reset_frame must be the fight.png detection frame (round_start_frame),
                        // not the calibration end frame (round_start_frame + 81), so that
                        // frames_since_reset in IN_BATTLE is measured from the actual round start.
                        impl->current_round_state = ScannerImpl::RoundState::IN_BATTLE;
                        impl->last_reset_frame = impl->round_start_frame;
                        // Call on_round_start with calibration result
                        if (impl->scan_handlers && impl->scan_handlers->on_round_start)
                        {
                            impl->scan_handlers->on_round_start(impl->round_index, &impl->current_calibration_result, impl->scan_ctx);
                        }
                        break;
                    }

                    // Check for fight logo (for round 2+)
                    bool round_started = update_round_state_lightweight(impl, frame);
                    if (round_started)
                    {
                        // Round started - call on_round_start
                        if (impl->scan_handlers && impl->scan_handlers->on_round_start)
                        {
                            impl->scan_handlers->on_round_start(impl->round_index, nullptr, impl->scan_ctx);
                        }
                    }
                    break;
                }

                case ScannerImpl::RoundState::IN_BATTLE:
                {
                    // Full analysis
                    analyze_battle_frame(impl, frame, &tel, &inp, &mov);

                    // Call on_frame callback
                    if (impl->scan_handlers && impl->scan_handlers->on_frame)
                    {
                        impl->scan_handlers->on_frame(&tel, &inp, &mov, impl->scan_ctx);
                    }
#ifdef SCANNER_DEBUG
                    if (impl->current_frame % 100 == 0)
                    {
                        cout << "[Scanner] Processing frame " << impl->current_frame << " (round " << impl->round_index << ")" << endl;
                    }
#endif
                    // Check for round end
                    string round_end_logo = impl->detect_round_end_logo(frame);
                    int frames_since_reset = impl->current_frame - impl->last_reset_frame;
                    bool min_interval_passed = (frames_since_reset >= impl->config.round_timer_gap_frames);

                    if (!round_end_logo.empty() && min_interval_passed)
                    {
                        // Round ended
                        compute_round_result(impl, round_end_logo);
                        impl->current_round_state = ScannerImpl::RoundState::WAIT_NEXT_OR_END;
                        impl->last_reset_frame = impl->current_frame;

                        if (impl->scan_handlers && impl->scan_handlers->on_round_end)
                        {
                            impl->scan_handlers->on_round_end(impl->round_index, &impl->current_round_result, impl->scan_ctx);
                        }
                    }
                    break;
                }

                case ScannerImpl::RoundState::WAIT_NEXT_OR_END:
                {
                    // Lightweight: logo detection only
                    update_round_state_lightweight(impl, frame);

                    if (impl->match_ended)
                    {
                        compute_match_result(impl);
                        if (impl->scan_handlers && impl->scan_handlers->on_match_end)
                        {
                            impl->scan_handlers->on_match_end(&impl->current_match_result, impl->scan_ctx);
                        }
                        return 0; // Normal completion
                    }
                    break;
                }

                case ScannerImpl::RoundState::MATCH_ENDED:
                {
                    compute_match_result(impl);
                    if (impl->scan_handlers && impl->scan_handlers->on_match_end)
                    {
                        impl->scan_handlers->on_match_end(&impl->current_match_result, impl->scan_ctx);
                    }
                    return 0; // Normal completion
                }
                }
            }

            // End of video reached
            if (impl->match_ended)
            {
                compute_match_result(impl);
                if (impl->scan_handlers && impl->scan_handlers->on_match_end)
                {
                    impl->scan_handlers->on_match_end(&impl->current_match_result, impl->scan_ctx);
                }
            }

            cout << "[Scanner] scanner_scan completed normally" << endl;
            return 0;
        }
        catch (const std::exception &e)
        {
            g_last_error = std::string("Exception in scanner_scan: ") + e.what();
            cout << "[Scanner] Exception: " << g_last_error << endl;
            return -1;
        }
        catch (...)
        {
            g_last_error = "Unknown exception in scanner_scan";
            cout << "[Scanner] Unknown exception in scanner_scan" << endl;
            return -1;
        }
    }

} // extern "C"