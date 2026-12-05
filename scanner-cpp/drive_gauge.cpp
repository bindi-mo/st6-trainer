#include "drive_gauge.h"
#include "hud_offset.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <numeric>
#include <iostream>
#include <vector>
#include <cmath>
#include <stdexcept>
#include <memory>

using namespace cv;
using namespace std;

namespace st6
{

// DriveGaugeDetectorImpl implementation
float DriveGaugeDetectorImpl::computePercentile(const cv::Mat& single_channel_float, double percentile) const {
    std::vector<float> values;
    values.reserve(single_channel_float.rows * single_channel_float.cols);
    for (int r = 0; r < single_channel_float.rows; ++r) {
        const float* row_ptr = single_channel_float.ptr<float>(r);
        for (int c = 0; c < single_channel_float.cols; ++c) {
            values.push_back(row_ptr[c]);
        }
    }
    if (values.empty()) return 0.0f;

    size_t idx = static_cast<size_t>((percentile / 100.0) * (values.size() - 1));
    std::nth_element(values.begin(), values.begin() + idx, values.end());
    return values[idx];
}

DriveGaugeDetectorImpl::DriveGaugeDetectorImpl(bool is_1p, int num_blocks)
    : is_1p_(is_1p),
      num_blocks_(num_blocks),
      last_valid_gauge_(static_cast<double>(num_blocks)),
      last_valid_ratios_(num_blocks, 1.0),
      last_valid_burnout_(false),
      burnout_effect_frames_left_(0) {}

GaugeAnalysisResult DriveGaugeDetectorImpl::analyzeGauge(const cv::Mat& roi_bgr, bool debug) {
    if (roi_bgr.empty()) {
        throw std::invalid_argument("入力画像が空です。");
    }

    // 2P側（画面右側）の場合は左右反転して1P側と同じ幾何学レイアウトに統一する
    cv::Mat working_bgr;
    if (is_1p_) {
        working_bgr = roi_bgr;
    } else {
        cv::flip(roi_bgr, working_bgr, 1);
    }

    int h = working_bgr.rows;
    int w = working_bgr.cols;

    // 1. 色を使わないため最大チャネル輝度（Max(B,G,R)）を抽出
    cv::Mat luminance(h, w, CV_32F);
    for (int r = 0; r < h; ++r) {
        const cv::Vec3b* src_ptr = working_bgr.ptr<cv::Vec3b>(r);
        float* dst_ptr = luminance.ptr<float>(r);
        for (int c = 0; c < w; ++c) {
            uchar max_val = std::max({src_ptr[c][0], src_ptr[c][1], src_ptr[c][2]});
            dst_ptr[c] = static_cast<float>(max_val);
        }
    }

    // ノイズ除去のための軽いガウシアンブラー
    cv::Mat blurred;
    cv::GaussianBlur(luminance, blurred, cv::Size(3, 3), 0);

    // 2. 6つの平行四辺形ROIの幾何学パラメータ定義
    int margin_x_left = static_cast<int>(w * 0.02);
    int margin_x_right = static_cast<int>(w * 0.02);
    double usable_w = static_cast<double>(w - (margin_x_left + margin_x_right));

    double block_step = usable_w / num_blocks_;
    double gap_ratio = 0.14;
    double block_w = block_step * (1.0 - gap_ratio);

    int y_top = static_cast<int>(h * 0.32);
    int y_bottom = static_cast<int>(h * 0.72);
    int slant_shift = static_cast<int>((y_bottom - y_top) * 0.65);

    cv::Mat debug_img;
    if (debug) {
        debug_img = working_bgr.clone();
    }

    // 3. 全体の輝度パーセンタイル算出
    float global_max_lum = computePercentile(blurred, 99.0);
    float global_min_lum = computePercentile(blurred, 10.0);

    // 画面暗転時やコントラストが極端に低い場合はオクルージョン扱いとして前回値を保持
    if (global_max_lum - global_min_lum < 30.0f) {
        return {last_valid_gauge_, last_valid_ratios_, last_valid_burnout_, true, debug_img};
    }

    // 基準となるしきい値
    float fill_threshold = global_min_lum + (global_max_lum - global_min_lum) * 0.58f;
    float border_threshold = global_min_lum + (global_max_lum - global_min_lum) * 0.45f;

    // --- 0. バーンアウト突入エフェクト中（70フレーム間）のロック処理 ---
    // エフェクト再生中はゲージ形状が特殊（砕け散る演出など）になるため、
    // 誤計測を防ぎ、強制的に「バーンアウト中・ゲージ0.0」を出力し続ける
    if (burnout_effect_frames_left_ > 0) {
        burnout_effect_frames_left_--;
        std::vector<double> zero_ratios(num_blocks_, 0.0);

        if (debug && !debug_img.empty()) {
            if (!is_1p_) cv::flip(debug_img, debug_img, 1);
            std::string msg = "BURNOUT EFFECT (" + std::to_string(burnout_effect_frames_left_) + "F)";
            cv::putText(debug_img, msg, cv::Point(10, h / 2),
                        cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(255, 255, 255), 1, cv::LINE_AA);
        }

        last_valid_gauge_ = 0.0;
        last_valid_ratios_ = zero_ratios;
        last_valid_burnout_ = true;
        return {0.0, zero_ratios, true, false, debug_img};
    }

    // 4. 枠線の可視性チェック（キャラクター重なり・オクルージョン検知）
    int border_sample_count = 0;
    int visible_border_count = 0;
    int y_border_top = std::max(0, static_cast<int>(h * 0.16));
    int y_border_bottom = std::min(h - 1, static_cast<int>(h * 0.84));
    int bottom_shift = static_cast<int>((y_border_bottom - y_border_top) * 0.65);

    for (int i = 0; i < num_blocks_; ++i) {
        double x_start = margin_x_left + i * block_step + (block_step * gap_ratio / 2.0);
        for (int s = 0; s < 5; ++s) {
            double ratio = (s + 0.5) / 5.0;
            int tx = static_cast<int>(x_start + ratio * block_w);
            int bx = tx + bottom_shift;

            if (tx >= 0 && tx < w) {
                border_sample_count++;
                if (blurred.at<float>(y_border_top, tx) > border_threshold) {
                    visible_border_count++;
                }
            }
            if (bx >= 0 && bx < w) {
                border_sample_count++;
                if (blurred.at<float>(y_border_bottom, bx) > border_threshold) {
                    visible_border_count++;
                }
            }
        }
    }

    double border_visibility = (border_sample_count > 0)
        ? static_cast<double>(visible_border_count) / border_sample_count
        : 0.0;

    // --- ROI全体のエッジ強度（砕け散りエフェクト・文字検知用） ---
    cv::Mat full_laplacian;
    cv::Laplacian(blurred, full_laplacian, CV_32F);
    cv::Scalar mean_full_lap, stddev_full_lap;
    cv::meanStdDev(full_laplacian, mean_full_lap, stddev_full_lap);
    double full_edge_stddev = stddev_full_lap[0];

    // --- オクルージョン（キャラ重なり）検知 ---
    // 枠線の65%以上が隠れている場合は「キャラクター等で隠れている」と判定
    if (border_visibility < 0.65) {
        // 【バーンアウト突入エフェクトのトリガー判定】
        // 枠線が崩れて見えない、かつ ROI全体に激しい破片・フラッシュのエッジ（full_edge_stddev > 35.0）が出ており、
        // かつ直前まで通常状態（非バーンアウト）だった場合は「バーンアウト突入瞬間」とみなす
        if (!last_valid_burnout_ && full_edge_stddev > 35.0 && global_max_lum > 200.0f) {
            burnout_effect_frames_left_ = BURNOUT_EFFECT_DURATION - 1;
            std::vector<double> zero_ratios(num_blocks_, 0.0);

            if (debug && !debug_img.empty()) {
                if (!is_1p_) cv::flip(debug_img, debug_img, 1);
                cv::putText(debug_img, "BURNOUT TRIGGERED (70F)", cv::Point(10, h / 2),
                            cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(255, 255, 255), 1, cv::LINE_AA);
            }

            last_valid_gauge_ = 0.0;
            last_valid_ratios_ = zero_ratios;
            last_valid_burnout_ = true;
            return {0.0, zero_ratios, true, false, debug_img};
        }

        if (debug && !debug_img.empty()) {
            if (!is_1p_) cv::flip(debug_img, debug_img, 1);
            cv::putText(debug_img, "OCCLUDED (HOLD)", cv::Point(10, h / 2),
                        cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar(255, 255, 255), 1, cv::LINE_AA);
        }
        // 誤検知を防ぐため、隠れる直前の有効なゲージ量とバーンアウト状態をそのまま返す
        return {last_valid_gauge_, last_valid_ratios_, last_valid_burnout_, true, debug_img};
    }

    // --- バーンアウト（Burnout）検知 ---
    // 1. ブロック間の「隙間（Gap）」の輝度チェック
    //    通常時は5箇所の隙間が暗いが、バーンアウト中は1本の回復バーに繋がるため隙間も明るく発光する
    int lit_gaps = 0;
    int total_gaps = num_blocks_ - 1;
    for (int g = 0; g < total_gaps; ++g) {
        double gap_center_top = margin_x_left + (g + 1) * block_step;
        double gap_sum = 0.0;
        int gap_pixels = 0;

        for (int y = y_top; y < y_bottom; ++y) {
            double y_progress = static_cast<double>(y - y_top) / std::max(1, y_bottom - y_top);
            int gx = static_cast<int>(gap_center_top + y_progress * slant_shift);
            if (gx >= 0 && gx < w) {
                gap_sum += blurred.at<float>(y, gx);
                gap_pixels++;
            }
        }

        if (gap_pixels > 0 && (gap_sum / gap_pixels) > fill_threshold) {
            lit_gaps++;
        }
    }

    // 2. 中央付近（「BURNOUT」文字・エフェクト領域）のエッジ強度（ラプラシアン分散）チェック
    int center_x = static_cast<int>(w * 0.30);
    int center_w = static_cast<int>(w * 0.40);
    cv::Rect center_roi(center_x, y_top, std::max(1, center_w), std::max(1, y_bottom - y_top));
    cv::Mat laplacian;
    cv::Laplacian(blurred(center_roi), laplacian, CV_32F);
    cv::Scalar mean_lap, stddev_lap;
    cv::meanStdDev(laplacian, mean_lap, stddev_lap);
    double edge_stddev = stddev_lap[0];

    // 隙間が1箇所以上発光して繋がっている、または「BURNOUT」文字による高周波エッジが強く出ている場合
    bool is_burnout = (lit_gaps >= 1) || (edge_stddev > 22.0);

    // 5. 各ブロックの平行四辺形スキャンによる充填率計算
    std::vector<double> block_ratios;
    block_ratios.reserve(num_blocks_);

    for (int i = 0; i < num_blocks_; ++i) {
        double x_start_top = margin_x_left + i * block_step + (block_step * gap_ratio / 2.0);
        double x_end_top = x_start_top + block_w;

        int horizontal_samples = 20;
        int filled_columns = 0;

        for (int col = 0; col < horizontal_samples; ++col) {
            double col_ratio = (col + 0.5) / horizontal_samples;
            double col_sum = 0.0;
            int col_count = 0;

            for (int y = y_top; y < y_bottom; ++y) {
                double y_progress = static_cast<double>(y - y_top) / std::max(1, y_bottom - y_top);
                double current_shift = y_progress * slant_shift;

                int sample_x = static_cast<int>(x_start_top + col_ratio * block_w + current_shift);
                if (sample_x >= 0 && sample_x < w) {
                    col_sum += blurred.at<float>(y, sample_x);
                    col_count++;
                }
            }

            if (col_count > 0 && (col_sum / col_count) > fill_threshold) {
                filled_columns++;
            }
        }

        double ratio = static_cast<double>(filled_columns) / horizontal_samples;
        if (ratio < 0.08) ratio = 0.0;
        else if (ratio > 0.92) ratio = 1.0;

        ratio = std::round(ratio * 100.0) / 100.0;
        block_ratios.push_back(ratio);

        if (debug && !debug_img.empty()) {
            std::vector<cv::Point> pts = {
                cv::Point(static_cast<int>(x_start_top), y_top),
                cv::Point(static_cast<int>(x_end_top), y_top),
                cv::Point(static_cast<int>(x_end_top + slant_shift), y_bottom),
                cv::Point(static_cast<int>(x_start_top + slant_shift), y_bottom)
            };
            int thickness = (ratio > 0.5) ? 2 : 1;
            cv::polylines(debug_img, pts, true, cv::Scalar(255, 255, 255), thickness);
        }
    }

    // 反転済み座標系では常に右端が中央側（1本目）となるため、右から左の順に並び替える
    std::vector<double> ordered_ratios = block_ratios;
    std::reverse(ordered_ratios.begin(), ordered_ratios.end());

    // デバッグ表示時は元の2Pの向きに戻す
    if (debug && !debug_img.empty() && !is_1p_) {
        cv::flip(debug_img, debug_img, 1);
    }

    double total_gauge = std::accumulate(ordered_ratios.begin(), ordered_ratios.end(), 0.0);
    total_gauge = std::round(total_gauge * 100.0) / 100.0;

    // 満タン（5.95以上）に到達していればバーンアウトは解除されているためガード
    if (total_gauge >= 5.95) {
        is_burnout = false;
    }

    if (debug && !debug_img.empty() && is_burnout) {
        cv::putText(debug_img, "BURNOUT", cv::Point(10, 14),
                    cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(255, 255, 255), 1, cv::LINE_AA);
    }

    // 正常に計測できたため、直前有効値キャッシュを更新
    last_valid_gauge_ = total_gauge;
    last_valid_ratios_ = ordered_ratios;
    last_valid_burnout_ = is_burnout;

    return {total_gauge, ordered_ratios, is_burnout, false, debug_img};
}

void DriveGaugeDetectorImpl::resetCache(double initial_gauge) {
    last_valid_gauge_ = initial_gauge;
    last_valid_ratios_.assign(num_blocks_, initial_gauge / num_blocks_);
    last_valid_burnout_ = false;
    burnout_effect_frames_left_ = 0;
}

// ============================================================================
// DriveGaugeDetector - Public Interface (adapted to use new algorithm)
// ============================================================================

DriveGaugeDetector::DriveGaugeDetector()
    : p1_detector_(std::make_unique<DriveGaugeDetectorImpl>(true, 6)),
      p2_detector_(std::make_unique<DriveGaugeDetectorImpl>(false, 6))
{
    // Initialize config with defaults
    config_ = DriveGaugeConfig{};
}

DriveGaugeDetector::~DriveGaugeDetector() = default;

void DriveGaugeDetector::set_config(const DriveGaugeConfig &cfg)
{
    config_ = cfg;
}

bool DriveGaugeDetector::initialize(const std::string &template_pack_path)
{
    // Verify template directory exists (for compatibility with other modules)
    // The new algorithm does NOT use template images - it uses geometric parameters
    std::string p1_path = template_pack_path + "/anchor/upper_p1_full_drive.png";
    std::string p2_path = template_pack_path + "/anchor/upper_p2_full_drive.png";
    std::string empty_path = template_pack_path + "/anchor/upper_dg_empty.png";

    cv::Mat p1_master = cv::imread(p1_path, cv::IMREAD_COLOR);
    cv::Mat p2_master = cv::imread(p2_path, cv::IMREAD_COLOR);
    cv::Mat empty_master = cv::imread(empty_path, cv::IMREAD_COLOR);

    if (p1_master.empty() || p2_master.empty() || empty_master.empty()) {
        std::cerr << "[DriveGauge] Warning: Template images not found at " << template_pack_path << "/anchor/" << std::endl;
        std::cerr << "[DriveGauge] New algorithm uses geometric parameters, templates not required for detection" << std::endl;
    }

    // Update config with actual template dimensions if available
    if (!p1_master.empty()) {
        config_.gauge_width = p1_master.cols;
        config_.gauge_height = p1_master.rows;
    }

    // Reset detectors to initial state (full gauge)
    p1_detector_->resetCache(6.0);
    p2_detector_->resetCache(6.0);

    std::cout << "[DriveGauge] Initialized with new luminance-based algorithm: "
              << "gauge_size=" << config_.gauge_width << "x" << config_.gauge_height << std::endl;

    return true;
}

void DriveGaugeDetector::detect(const cv::Mat &normalized_frame,
                                int top_y_offset_px,
                                DriveGaugeReading &out_p1,
                                DriveGaugeReading &out_p2)
{
    // Initialize output
    out_p1 = DriveGaugeReading{};
    out_p2 = DriveGaugeReading{};

    int p1_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P1;
    int p2_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P2;
    int drive_y = hud_offset::TIMER_TOP_Y + top_y_offset_px + hud_offset::DRIVE_GAUGE_Y;
    int drive_w = config_.gauge_width;
    int drive_h = config_.gauge_height;

    // Frame boundary check
    if (p1_x < 0 || p1_x + drive_w > normalized_frame.cols ||
        p2_x < 0 || p2_x + drive_w > normalized_frame.cols ||
        drive_y < 0 || drive_y + drive_h > normalized_frame.rows)
    {
        std::cerr << "[DriveGauge] ROI out of bounds: p1_x=" << p1_x
                  << " p2_x=" << p2_x << " drive_y=" << drive_y << std::endl;
        return;
    }

    // Extract ROIs
    cv::Mat p1_roi = normalized_frame(cv::Rect(p1_x, drive_y, drive_w, drive_h));
    cv::Mat p2_roi = normalized_frame(cv::Rect(p2_x, drive_y, drive_w, drive_h));

    // Analyze using new algorithm (debug = false for production)
    bool debug = false;
    GaugeAnalysisResult p1_result = p1_detector_->analyzeGauge(p1_roi, debug);
    GaugeAnalysisResult p2_result = p2_detector_->analyzeGauge(p2_roi, debug);

    // Convert to DriveGaugeReading format
    // Block order: block_ratios[0] = block 1 (center-most), block_ratios[5] = block 6 (outer-most)
    for (int i = 0; i < 6; i++) {
        out_p1.blocks[i].value = (i < (int)p1_result.block_ratios.size()) ? p1_result.block_ratios[i] : 0.0;
        out_p1.blocks[i].confidence = out_p1.blocks[i].value > 0.0 ? 1.0 : 0.0;
        out_p1.blocks[i].occluded = p1_result.is_occluded;

        out_p2.blocks[i].value = (i < (int)p2_result.block_ratios.size()) ? p2_result.block_ratios[i] : 0.0;
        out_p2.blocks[i].confidence = out_p2.blocks[i].value > 0.0 ? 1.0 : 0.0;
        out_p2.blocks[i].occluded = p2_result.is_occluded;
    }

    out_p1.total_value = p1_result.total_gauge;
    out_p1.filled_blocks = 0;
    for (int i = 0; i < 6; i++) {
        if (out_p1.blocks[i].value > 0.95) out_p1.filled_blocks++;
    }

    out_p2.total_value = p2_result.total_gauge;
    out_p2.filled_blocks = 0;
    for (int i = 0; i < 6; i++) {
        if (out_p2.blocks[i].value > 0.95) out_p2.filled_blocks++;
    }

    // Burnout status
    out_p1.burnout = p1_result.is_burnout;
    out_p1.burnout_active = p1_result.is_burnout;
    out_p1.burnout_frame_counter = p1_result.is_burnout ? 1 : 0;
    out_p1.burnout_gauge_value = p1_result.is_burnout ? 0.0 : out_p1.total_value / 6.0;

    out_p2.burnout = p2_result.is_burnout;
    out_p2.burnout_active = p2_result.is_burnout;
    out_p2.burnout_frame_counter = p2_result.is_burnout ? 1 : 0;
    out_p2.burnout_gauge_value = p2_result.is_burnout ? 0.0 : out_p2.total_value / 6.0;

    // Drive low detection (2 blocks or less)
    out_p1.drive_low = (out_p1.filled_blocks <= config_.low_drive_threshold_blocks);
    out_p2.drive_low = (out_p2.filled_blocks <= config_.low_drive_threshold_blocks);
}

} // namespace st6