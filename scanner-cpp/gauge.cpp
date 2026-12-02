#include "gauge.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <numeric>
#include <iostream>

using namespace cv;
using namespace std;

namespace st6
{

    GaugeDetector::GaugeDetector()
    {
        // デフォルト設定 (OpenCV HSV: H 0-179, S 0-255, V 0-255)
        config_.hp_hsv_min = Scalar(40, 50, 50);    // 緑/黄 HP ゲージ
        config_.hp_hsv_max = Scalar(90, 255, 255);
        config_.drive_hsv_min = Scalar(15, 100, 100); // オレンジ Drive ゲージ
        config_.drive_hsv_max = Scalar(35, 255, 255);
        config_.sa_hsv_min = Scalar(100, 50, 50);   // 青 SA ゲージ
        config_.sa_hsv_max = Scalar(130, 255, 255);
        config_.occluded_threshold = 10;
        config_.min_confidence = 0.5;
    }

    GaugeDetector::~GaugeDetector() {}

    void GaugeDetector::set_config(const GaugeConfig &cfg)
    {
        config_ = cfg;
    }

    double GaugeDetector::compute_fill_ratio(const Mat &mask, int total_width)
    {
        if (total_width <= 0)
            return 0.0;

        // 左から右への連続した白ピクセル数を測定 (ゲージは左から充填される)
        int fill_px = 0;
        for (int x = 0; x < total_width; x++)
        {
            bool column_has_white = false;
            for (int y = 0; y < mask.rows; y++)
            {
                if (mask.at<uchar>(y, x) > 0)
                {
                    column_has_white = true;
                    break;
                }
            }
            if (column_has_white)
                fill_px++;
            else
                break; // 最初の空き列でストップ
        }

        return static_cast<double>(fill_px) / static_cast<double>(total_width);
    }

    GaugeReading GaugeDetector::detect_gauge_bar(const Mat &hsv_roi,
                                                 const Scalar &hsv_min,
                                                 const Scalar &hsv_max,
                                                 int gauge_height_px)
    {
        GaugeReading reading;
        reading.value = 0.0;
        reading.confidence = 0.0;
        reading.occluded = false;
        reading.fill_px = 0;
        reading.total_px = 0;

        // HSV マスク生成
        Mat mask;
        inRange(hsv_roi, hsv_min, hsv_max, mask);

        // ノイズ除去 (モルフォロジカルオープニング)
        Mat kernel = getStructuringElement(MORPH_RECT, Size(3, 3));
        morphologyEx(mask, mask, MORPH_OPEN, kernel);

        // ゲージバーの高さ (ROI の下部に配置されていると仮定)
        int bar_y_start = max(0, hsv_roi.rows - gauge_height_px);
        Mat bar_region = mask.rowRange(bar_y_start, hsv_roi.rows);

        // 充填率計算
        int total_width = bar_region.cols;
        reading.total_px = total_width * bar_region.rows;

        // 白ピクセル数
        int white_px = countNonZero(bar_region);
        reading.fill_px = white_px;

        // 充填率 (左からの連続充填を優先)
        double fill_ratio = compute_fill_ratio(bar_region, total_width);
        reading.value = std::min(std::max(fill_ratio, 0.0), 1.0);

        // 信頼度: ゲージ領域に十分な色が検出できたか
        double color_ratio = static_cast<double>(white_px) /
                             static_cast<double>(total_width * bar_region.rows);
        reading.confidence = std::min(color_ratio * 5.0, 1.0); // スケーリング

        // 遮蔽判定: 白ピクセルが閾値未満なら遮蔽とみなす
        reading.occluded = (white_px < config_.occluded_threshold);

        return reading;
    }

    bool GaugeDetector::detect_burnout(const Mat &hsv_roi)
    {
        // バーンアウト: ゲージが赤色 (HSV 赤領域) または点滅
        Mat red_mask;
        inRange(hsv_roi, Scalar(0, 100, 100), Scalar(10, 255, 255), red_mask);
        Mat red_mask2;
        inRange(hsv_roi, Scalar(170, 100, 100), Scalar(179, 255, 255), red_mask2);
        red_mask |= red_mask2;

        int red_px = countNonZero(red_mask);
        return red_px > config_.occluded_threshold * 5;
    }

    FrameGauges GaugeDetector::detect(const Mat &frame,
                                      int upper_y_start, int upper_y_end,
                                      int lower_y_start, int lower_y_end)
    {
        FrameGauges gauges;
        memset(&gauges, 0, sizeof(gauges));

        // HSV 変換
        Mat hsv;
        if (frame.channels() == 3)
            cvtColor(frame, hsv, COLOR_BGR2HSV);
        else
            hsv = frame.clone();

        // 上部 HUD 領域 (HP/Drive/キャラ名)
        Mat upper_roi = hsv.rowRange(upper_y_start, upper_y_end);

        // 下部 HUD 領域 (SA/フレームメーター)
        Mat lower_roi = hsv.rowRange(lower_y_start, lower_y_end);

        // P1 ゲージ (左側: x 0-960)
        Mat p1_upper = upper_roi.colRange(0, upper_roi.cols / 2);
        Mat p1_lower = lower_roi.colRange(0, lower_roi.cols / 2);

        // P2 ゲージ (右側: x 960-1920)
        Mat p2_upper = upper_roi.colRange(upper_roi.cols / 2, upper_roi.cols);
        Mat p2_lower = lower_roi.colRange(lower_roi.cols / 2, lower_roi.cols);

        // HP ゲージ: 上部領域の上部 (y 0-30% of upper band)
        int hp_h = max(1, (upper_y_end - upper_y_start) / 4);
        Mat p1_hp_roi = p1_upper.rowRange(0, hp_h);
        Mat p2_hp_roi = p2_upper.rowRange(0, hp_h);

        gauges.hp_p1 = detect_gauge_bar(p1_hp_roi, config_.hp_hsv_min, config_.hp_hsv_max, hp_h);
        gauges.hp_p2 = detect_gauge_bar(p2_hp_roi, config_.hp_hsv_min, config_.hp_hsv_max, hp_h);

        // Drive ゲージ: 上部領域の中部
        int drive_y_start = hp_h;
        int drive_h = max(1, (upper_y_end - upper_y_start) / 4);
        Mat p1_drive_roi = p1_upper.rowRange(drive_y_start, drive_y_start + drive_h);
        Mat p2_drive_roi = p2_upper.rowRange(drive_y_start, drive_y_start + drive_h);

        gauges.drive_p1 = detect_gauge_bar(p1_drive_roi, config_.drive_hsv_min, config_.drive_hsv_max, drive_h);
        gauges.drive_p2 = detect_gauge_bar(p2_drive_roi, config_.drive_hsv_min, config_.drive_hsv_max, drive_h);

        // SA ゲージ: 下部領域
        int sa_h = max(1, (lower_y_end - lower_y_start) / 3);
        Mat p1_sa_roi = p1_lower.rowRange(0, sa_h);
        Mat p2_sa_roi = p2_lower.rowRange(0, sa_h);

        gauges.sa_p1 = detect_gauge_bar(p1_sa_roi, config_.sa_hsv_min, config_.sa_hsv_max, sa_h);
        gauges.sa_p2 = detect_gauge_bar(p2_sa_roi, config_.sa_hsv_min, config_.sa_hsv_max, sa_h);

        // バーンアウト判定 (HP ゲージ領域の赤検出)
        gauges.in_burnout_p1 = detect_burnout(p1_hp_roi) ? 1 : 0;
        gauges.in_burnout_p2 = detect_burnout(p2_hp_roi) ? 1 : 0;

        // ゲージ値が閾値未満なら 0 にクランプ (ノイズ除去)
        if (gauges.hp_p1.confidence < config_.min_confidence)
            gauges.hp_p1.value = 0.0;
        if (gauges.hp_p2.confidence < config_.min_confidence)
            gauges.hp_p2.value = 0.0;
        if (gauges.drive_p1.confidence < config_.min_confidence)
            gauges.drive_p1.value = 0.0;
        if (gauges.drive_p2.confidence < config_.min_confidence)
            gauges.drive_p2.value = 0.0;
        if (gauges.sa_p1.confidence < config_.min_confidence)
            gauges.sa_p1.value = 0.0;
        if (gauges.sa_p2.confidence < config_.min_confidence)
            gauges.sa_p2.value = 0.0;

        // SA ゲージ値を整数化 (0-3 段階など)
        gauges.sa_p1.value = std::round(gauges.sa_p1.value * 3.0) / 3.0;
        gauges.sa_p2.value = std::round(gauges.sa_p2.value * 3.0) / 3.0;

        return gauges;
    }

// ===== DriveGaugeDetector Implementation =====

DriveGaugeDetector::DriveGaugeDetector()
{
    // マスクは未初期化
    p1_max_pixels_total_ = 0;
    p2_max_pixels_total_ = 0;
    for (int i = 0; i < 6; i++) {
        p1_max_pixels_per_block_[i] = 0;
        p2_max_pixels_per_block_[i] = 0;
    }
}

DriveGaugeDetector::~DriveGaugeDetector() {}

void DriveGaugeDetector::set_config(const DriveGaugeConfig &cfg)
{
    config_ = cfg;
}

bool DriveGaugeDetector::initialize(const std::string &template_pack_path)
{
    // P1 マスター画像読み込み
    std::string p1_path = template_pack_path + "/anchor/upper_p1_full_drive.png";
    cv::Mat p1_master = cv::imread(p1_path, cv::IMREAD_GRAYSCALE);
    if (p1_master.empty()) {
        std::cerr << "[DriveGauge] Failed to load P1 master: " << p1_path << std::endl;
        return false;
    }

    // P2 マスター画像読み込み
    std::string p2_path = template_pack_path + "/anchor/upper_p2_full_drive.png";
    cv::Mat p2_master = cv::imread(p2_path, cv::IMREAD_GRAYSCALE);
    if (p2_master.empty()) {
        std::cerr << "[DriveGauge] Failed to load P2 master: " << p2_path << std::endl;
        return false;
    }

    // P1 マスク生成
    if (!build_masks_from_master(p1_master,
                                 p1_outer_frame_mask_,
                                 p1_inner_masks_,
                                 p1_inner_mask_all_,
                                 p1_max_pixels_per_block_,
                                 p1_max_pixels_total_)) {
        std::cerr << "[DriveGauge] Failed to build P1 masks" << std::endl;
        return false;
    }

    // P2 マスク生成
    if (!build_masks_from_master(p2_master,
                                 p2_outer_frame_mask_,
                                 p2_inner_masks_,
                                 p2_inner_mask_all_,
                                 p2_max_pixels_per_block_,
                                 p2_max_pixels_total_)) {
        std::cerr << "[DriveGauge] Failed to build P2 masks" << std::endl;
        return false;
    }

    std::cout << "[DriveGauge] Initialized: P1 max_pixels_total=" << p1_max_pixels_total_
              << " P2 max_pixels_total=" << p2_max_pixels_total_
              << " p1_outer_mask_empty=" << p1_outer_frame_mask_.empty()
              << " p2_outer_mask_empty=" << p2_outer_frame_mask_.empty() << std::endl;

    return true;
}

bool DriveGaugeDetector::build_masks_from_master(const cv::Mat &master_image,
                                                 cv::Mat &outer_frame_mask,
                                                 cv::Mat inner_masks_[6],
                                                 cv::Mat &inner_mask_all,
                                                 int max_pixels_per_block_[6],
                                                 int &max_pixels_total)
{
    // 二値化
    cv::Mat binary;
    cv::threshold(master_image, binary, config_.binarize_threshold, 255, cv::THRESH_BINARY);

    // 輪郭抽出
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(binary, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);

    // 面積フィルタ (ノイズ除去)
    std::vector<std::vector<cv::Point>> filtered;
    for (const auto &c : contours) {
        if (cv::contourArea(c) > config_.min_contour_area) {
            filtered.push_back(c);
        }
    }

    // 6ブロックであることを確認
    if (filtered.size() != 6) {
        std::cerr << "[DriveGauge] Expected 6 blocks, found " << filtered.size() << std::endl;
        return false;
    }

    // X座標でソート (左→右)
    std::sort(filtered.begin(), filtered.end(),
              [](const std::vector<cv::Point> &a, const std::vector<cv::Point> &b) {
                  return cv::boundingRect(a).x < cv::boundingRect(b).x;
              });

    // 外枠マスク生成 (枠線のみ)
    outer_frame_mask = cv::Mat::zeros(master_image.size(), CV_8UC1);
    std::vector<std::vector<cv::Point>> all_contours = filtered;
    cv::drawContours(outer_frame_mask, all_contours, -1, 255, config_.frame_thickness);

    // 内部マスク生成 (ブロック別)
    inner_mask_all = cv::Mat::zeros(master_image.size(), CV_8UC1);
    for (int i = 0; i < 6; i++) {
        // 輪郭を内側にオフセット (枠線分縮小)
        std::vector<cv::Point> inner_contour = shrink_contour(filtered[i], config_.frame_thickness);

        inner_masks_[i] = cv::Mat::zeros(master_image.size(), CV_8UC1);
        std::vector<std::vector<cv::Point>> poly{inner_contour};
        cv::fillPoly(inner_masks_[i], poly, 255);

        // 最大ピクセル数記録
        max_pixels_per_block_[i] = cv::countNonZero(inner_masks_[i]);

        // 合算マスクに追加
        inner_mask_all |= inner_masks_[i];
    }

    max_pixels_total = cv::countNonZero(inner_mask_all);

    return true;
}

void DriveGaugeDetector::detect(const cv::Mat &normalized_frame,
                                int top_y_offset_px,
                                DriveGaugeReading &out_p1,
                                DriveGaugeReading &out_p2)
{
    // P1/P2 結果を初期化
    out_p1 = DriveGaugeReading{};
    out_p2 = DriveGaugeReading{};

    // ROI 位置計算 (hud_offset 定数使用)
    constexpr int TIMER_TOP_X = 912;
    constexpr int DRIVE_GAUGE_P1 = -352;
    constexpr int DRIVE_GAUGE_P2 = 114;
    constexpr int DRIVE_GAUGE_Y = 87;

    int p1_x = TIMER_TOP_X + DRIVE_GAUGE_P1;  // 560
    int p2_x = TIMER_TOP_X + DRIVE_GAUGE_P2;  // 1026
    int drive_y = top_y_offset_px + DRIVE_GAUGE_Y;
    int drive_w = config_.gauge_width;   // 337
    int drive_h = config_.gauge_height;  // 22

    // フレーム境界チェック
    if (p1_x < 0 || p1_x + drive_w > normalized_frame.cols ||
        p2_x < 0 || p2_x + drive_w > normalized_frame.cols ||
        drive_y < 0 || drive_y + drive_h > normalized_frame.rows) {
        std::cerr << "[DriveGauge] ROI out of bounds: p1_x=" << p1_x
                  << " p2_x=" << p2_x << " drive_y=" << drive_y << std::endl;
        return;
    }

    // ROI 切り出し
    cv::Mat p1_roi = normalized_frame(cv::Rect(p1_x, drive_y, drive_w, drive_h));
    cv::Mat p2_roi = normalized_frame(cv::Rect(p2_x, drive_y, drive_w, drive_h));

    // HSV 変換
    cv::Mat p1_hsv, p2_hsv;
    cv::cvtColor(p1_roi, p1_hsv, cv::COLOR_BGR2HSV);
    cv::cvtColor(p2_roi, p2_hsv, cv::COLOR_BGR2HSV);

    // マスクが初期化されていない場合はスキップ
    if (p1_outer_frame_mask_.empty() || p2_outer_frame_mask_.empty()) {
        std::cerr << "[DriveGauge] Masks not initialized: p1_empty=" << p1_outer_frame_mask_.empty()
                  << " p2_empty=" << p2_outer_frame_mask_.empty() << std::endl;
        return;
    }

    // ステップ 2-2: バーンアウト判定 (P1/P2 別)
    cv::Mat p1_v, p2_v;
    cv::extractChannel(p1_hsv, p1_v, 2);  // Vチャンネル
    cv::extractChannel(p2_hsv, p2_v, 2);

    double p1_frame_brightness = cv::mean(p1_v, p1_outer_frame_mask_)[0];
    double p2_frame_brightness = cv::mean(p2_v, p2_outer_frame_mask_)[0];

    bool p1_burnout = p1_frame_brightness < config_.burnout_frame_threshold;
    bool p2_burnout = p2_frame_brightness < config_.burnout_frame_threshold;

    out_p1.burnout = p1_burnout;
    out_p2.burnout = p2_burnout;

    // バーンアウト時は残量 0 で即返却
    if (p1_burnout && p2_burnout) {
        return;
    }

    // ステップ 2-3: ゲージ色マスク生成
    cv::Mat p1_gauge_mask, p2_gauge_mask;
    cv::inRange(p1_hsv, config_.gauge_hsv_min, config_.gauge_hsv_max, p1_gauge_mask);
    cv::inRange(p2_hsv, config_.gauge_hsv_min, config_.gauge_hsv_max, p2_gauge_mask);

    // ノイズ除去
    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
    cv::morphologyEx(p1_gauge_mask, p1_gauge_mask, cv::MORPH_OPEN, kernel);
    cv::morphologyEx(p2_gauge_mask, p2_gauge_mask, cv::MORPH_OPEN, kernel);

    // ステップ 2-4: ブロック単位残量計測 (P1)
    if (!p1_burnout) {
        out_p1.total_value = 0.0;
        out_p1.filled_blocks = 0;
        for (int i = 0; i < 6; i++) {
            out_p1.blocks[i] = measure_block(p1_hsv, p1_inner_masks_[i], p1_max_pixels_per_block_[i]);
            out_p1.total_value += out_p1.blocks[i].value;
            if (out_p1.blocks[i].value > 0.95) {
                out_p1.filled_blocks++;
            }
        }
        out_p1.total_value = std::clamp(out_p1.total_value, 0.0, 6.0);
    }

    // ステップ 2-4: ブロック単位残量計測 (P2)
    if (!p2_burnout) {
        out_p2.total_value = 0.0;
        out_p2.filled_blocks = 0;
        for (int i = 0; i < 6; i++) {
            out_p2.blocks[i] = measure_block(p2_hsv, p2_inner_masks_[i], p2_max_pixels_per_block_[i]);
            out_p2.total_value += out_p2.blocks[i].value;
            if (out_p2.blocks[i].value > 0.95) {
                out_p2.filled_blocks++;
            }
        }
        out_p2.total_value = std::clamp(out_p2.total_value, 0.0, 6.0);
    }

    // ステップ 2-5: 時間平滑化 (P1)
    if (!p1_burnout) {
        for (int i = 0; i < 6; i++) {
            p1_history_[i].push_back(out_p1.blocks[i].value);
            if (static_cast<int>(p1_history_[i].size()) > config_.smoothing_frames) {
                p1_history_[i].pop_front();
            }
            double avg = std::accumulate(p1_history_[i].begin(), p1_history_[i].end(), 0.0) /
                         static_cast<double>(p1_history_[i].size());
            out_p1.blocks[i].value = avg;
        }
        p1_total_history_.push_back(out_p1.total_value);
        if (static_cast<int>(p1_total_history_.size()) > config_.smoothing_frames) {
            p1_total_history_.pop_front();
        }
        out_p1.total_value = std::accumulate(p1_total_history_.begin(), p1_total_history_.end(), 0.0) /
                             static_cast<double>(p1_total_history_.size());
        out_p1.total_value = std::clamp(out_p1.total_value, 0.0, 6.0);
    }

    // ステップ 2-5: 時間平滑化 (P2)
    if (!p2_burnout) {
        for (int i = 0; i < 6; i++) {
            p2_history_[i].push_back(out_p2.blocks[i].value);
            if (static_cast<int>(p2_history_[i].size()) > config_.smoothing_frames) {
                p2_history_[i].pop_front();
            }
            double avg = std::accumulate(p2_history_[i].begin(), p2_history_[i].end(), 0.0) /
                         static_cast<double>(p2_history_[i].size());
            out_p2.blocks[i].value = avg;
        }
        p2_total_history_.push_back(out_p2.total_value);
        if (static_cast<int>(p2_total_history_.size()) > config_.smoothing_frames) {
            p2_total_history_.pop_front();
        }
        out_p2.total_value = std::accumulate(p2_total_history_.begin(), p2_total_history_.end(), 0.0) /
                             static_cast<double>(p2_total_history_.size());
        out_p2.total_value = std::clamp(out_p2.total_value, 0.0, 6.0);
    }
}

bool DriveGaugeDetector::check_burnout(const cv::Mat &hsv_roi, const cv::Mat &outer_frame_mask) const
{
    cv::Mat v_channel;
    cv::extractChannel(hsv_roi, v_channel, 2);
    double brightness = cv::mean(v_channel, outer_frame_mask)[0];
    return brightness < config_.burnout_frame_threshold;
}

BlockReading DriveGaugeDetector::measure_block(const cv::Mat &hsv_roi,
                                               const cv::Mat &inner_mask,
                                               int max_pixels) const
{
    BlockReading reading{};

    // ゲージ色マスク生成
    cv::Mat gauge_mask;
    cv::inRange(hsv_roi, config_.gauge_hsv_min, config_.gauge_hsv_max, gauge_mask);

    // ノイズ除去
    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
    cv::morphologyEx(gauge_mask, gauge_mask, cv::MORPH_OPEN, kernel);

    // 内部マスク適用
    cv::Mat masked;
    cv::bitwise_and(gauge_mask, inner_mask, masked);
    int current_pixels = cv::countNonZero(masked);

    // 残量割合
    double ratio = max_pixels > 0
                       ? static_cast<double>(current_pixels) / static_cast<double>(max_pixels)
                       : 0.0;

    reading.value = std::clamp(ratio, 0.0, 1.0);
    reading.confidence = std::min(ratio * 2.0, 1.0);
    reading.occluded = (current_pixels < config_.occluded_threshold);

    return reading;
}

std::vector<cv::Point> DriveGaugeDetector::shrink_contour(const std::vector<cv::Point> &contour,
                                                          int offset_px) const
{
    // 輪郭の外接矩形を取得
    cv::Rect rect = cv::boundingRect(contour);

    // 内側にオフセット (枠線分縮小)
    int shrink = offset_px;
    cv::Rect inner_rect(rect.x + shrink, rect.y + shrink,
                        rect.width - 2 * shrink, rect.height - 2 * shrink);

    // 有効範囲チェック
    if (inner_rect.width <= 0 || inner_rect.height <= 0) {
        return contour;  // 縮小不可の場合は元の輪郭を返す
    }

    // 内接矩形の4頂点を返す (簡易的な内側オフセット)
    std::vector<cv::Point> inner_contour;
    inner_contour.push_back(cv::Point(inner_rect.x, inner_rect.y));
    inner_contour.push_back(cv::Point(inner_rect.x + inner_rect.width, inner_rect.y));
    inner_contour.push_back(cv::Point(inner_rect.x + inner_rect.width, inner_rect.y + inner_rect.height));
    inner_contour.push_back(cv::Point(inner_rect.x, inner_rect.y + inner_rect.height));

    return inner_contour;
}

} // namespace st6
