#include "gauge.h"
#include "hud_offset.h"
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
        config_.hp_hsv_min_p1 = cv::Scalar(0, 100, 100); // HP ゲージ P1 (赤)
        config_.hp_hsv_max_p1 = cv::Scalar(10, 255, 255);
        config_.hp_hsv_min_p2 = cv::Scalar(100, 100, 100); // HP ゲージ P2 (青)
        config_.hp_hsv_max_p2 = cv::Scalar(130, 255, 255);
        config_.drive_hsv_min = Scalar(160, 100, 100); // 黄緑 Drive ゲージ
        config_.drive_hsv_max = Scalar(175, 255, 255);
        config_.sa_hsv_min_p1 = Scalar(100, 50, 50); // 赤 SA ゲージ
        config_.sa_hsv_max_p1 = Scalar(130, 255, 255);
        config_.sa_hsv_min_p2 = Scalar(35, 80, 80); // 青 SA ゲージ
        config_.sa_hsv_max_p2 = Scalar(70, 255, 255);
        config_.occluded_threshold = 10;
        config_.min_confidence = 0.3;
    }

    GaugeDetector::~GaugeDetector() {}

    void GaugeDetector::set_config(const GaugeConfig &cfg)
    {
        config_ = cfg;
    }

    GaugeReading GaugeDetector::detect_gauge_bar(const Mat &hsv_roi,
                                                 const Scalar &hsv_min,
                                                 const Scalar &hsv_max,
                                                 int bar_height_px,
                                                 bool fill_from_right)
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
        int bar_y_start = max(0, hsv_roi.rows - bar_height_px);
        Mat bar_region = mask.rowRange(bar_y_start, hsv_roi.rows);

        // 充填率計算
        int total_width = bar_region.cols;
        reading.total_px = total_width * bar_region.rows;

        // 白ピクセル数
        int white_px = countNonZero(bar_region);
        reading.fill_px = white_px;

        // 充填率 (左から、または右からの連続充填を優先)
        double fill_ratio;
        if (fill_from_right)
        {
            // 右端から左へ測定 (P2 用)
            int leftmost_white = -1;
            for (int x = total_width - 1; x >= 0; x--)
            {
                bool column_has_white = false;
                for (int y = 0; y < bar_region.rows; y++)
                {
                    if (bar_region.at<uchar>(y, x) > 0)
                    {
                        column_has_white = true;
                        break;
                    }
                }
                if (column_has_white)
                    leftmost_white = x;
            }
            if (leftmost_white < 0)
                fill_ratio = 0.0;
            else
                fill_ratio = static_cast<double>(total_width - leftmost_white) / static_cast<double>(total_width);
        }
        else
        {
            // 左端から右へ測定 (P1 用)
            int rightmost_white = -1;
            for (int x = 0; x < total_width; x++)
            {
                bool column_has_white = false;
                for (int y = 0; y < bar_region.rows; y++)
                {
                    if (bar_region.at<uchar>(y, x) > 0)
                    {
                        column_has_white = true;
                        break;
                    }
                }
                if (column_has_white)
                    rightmost_white = x;
            }
            if (rightmost_white < 0)
                fill_ratio = 0.0;
            else
                fill_ratio = static_cast<double>(rightmost_white + 1) / static_cast<double>(total_width);
        }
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
                                      int top_y_offset, int bottom_y_offset,
                                      const Size &hp_p1_size, const Size &hp_p2_size)
    {
        FrameGauges gauges;
        memset(&gauges, 0, sizeof(gauges));

        // HSV 変換
        Mat hsv;
        if (frame.channels() == 3)
            cvtColor(frame, hsv, COLOR_BGR2HSV);
        else
            hsv = frame.clone();

        // ヘルパー: ROI の Y 範囲をフレーム境界内にクランプ
        auto clamp_roi_y = [&](int y_start, int y_end)
        {
            y_start = std::max(0, std::min(y_start, frame.rows - 1));
            y_end = std::max(y_start + 1, std::min(y_end, frame.rows));
            return std::make_pair(y_start, y_end);
        };

        // ===== HP ゲージ =====
        // Y 位置: TIMER_TOP_Y + top_y_offset + HP_GAUGE_Y
        // top_y_offset は TIMER_TOP_Y からのオフセット
        int hp_y = hud_offset::TIMER_TOP_Y + top_y_offset + hud_offset::HP_GAUGE_Y;
        int actual_timer_x = hud_offset::TIMER_TOP_X;  // Xオフセットは不要（キャリブレーションで変化しない）
        Mat p1_hp_roi, p2_hp_roi;
        if (hp_p1_size.width > 0 && hp_p1_size.height > 0 &&
            hp_p2_size.width > 0 && hp_p2_size.height > 0)
        {
            auto [p1_hp_ys, p1_hp_ye] = clamp_roi_y(hp_y, hp_y + hp_p1_size.height);
            auto [p2_hp_ys, p2_hp_ye] = clamp_roi_y(hp_y, hp_y + hp_p2_size.height);
            int p1_hp_x = actual_timer_x + hud_offset::HP_GAUGE_P1;
            int p2_hp_x = actual_timer_x + hud_offset::HP_GAUGE_P2;
            p1_hp_roi = hsv.rowRange(p1_hp_ys, p1_hp_ye)
                            .colRange(p1_hp_x, p1_hp_x + hp_p1_size.width);
            p2_hp_roi = hsv.rowRange(p2_hp_ys, p2_hp_ye)
                            .colRange(p2_hp_x, p2_hp_x + hp_p2_size.width);
            gauges.hp_p1 = detect_gauge_bar(p1_hp_roi, config_.hp_hsv_min_p1, config_.hp_hsv_max_p1,
                                            hp_p1_size.height, false);
            gauges.hp_p2 = detect_gauge_bar(p2_hp_roi, config_.hp_hsv_min_p2, config_.hp_hsv_max_p2,
                                            hp_p2_size.height, true);
        }

        // ===== SA ゲージ =====
        // Y 位置: bottom_y_offset (キャリブレーションで検出された SA ブラケット位置)
        int sa_y = bottom_y_offset;
        auto [sa_ys, sa_ye] = clamp_roi_y(sa_y, sa_y + SA_GAUGE_HEIGHT);

        // SA ゲージ実位置 (canonical 1920x1080)
        int p1_sa_x_start = SA_GAUGE_P1_X;
        int p1_sa_x_end = std::min(p1_sa_x_start + SA_GAUGE_WIDTH, frame.cols);
        int p2_sa_x_start = SA_GAUGE_P2_X;
        int p2_sa_x_end = std::min(p2_sa_x_start + SA_GAUGE_WIDTH, frame.cols);

        Mat p1_sa_roi = hsv.rowRange(sa_ys, sa_ye).colRange(p1_sa_x_start, p1_sa_x_end);
        Mat p2_sa_roi = hsv.rowRange(sa_ys, sa_ye).colRange(p2_sa_x_start, p2_sa_x_end);

        gauges.sa_p1 = detect_gauge_bar(p1_sa_roi, config_.sa_hsv_min_p1, config_.sa_hsv_max_p1, SA_GAUGE_HEIGHT, true);
        gauges.sa_p2 = detect_gauge_bar(p2_sa_roi, config_.sa_hsv_min_p2, config_.sa_hsv_max_p2, SA_GAUGE_HEIGHT, false);

        // バーンアウト判定 (HP ゲージ領域の赤検出)
        if (!p1_hp_roi.empty())
            gauges.in_burnout_p1 = detect_burnout(p1_hp_roi) ? 1 : 0;
        if (!p2_hp_roi.empty())
            gauges.in_burnout_p2 = detect_burnout(p2_hp_roi) ? 1 : 0;

        // ゲージ値が閾値未満なら 0 にクランプ (ノイズ除去)
        if (gauges.hp_p1.confidence < config_.min_confidence)
            gauges.hp_p1.value = 0.0;
        if (gauges.hp_p2.confidence < config_.min_confidence)
            gauges.hp_p2.value = 0.0;
        if (gauges.sa_p1.confidence < config_.min_confidence)
            gauges.sa_p1.value = 0.0;
        if (gauges.sa_p2.confidence < config_.min_confidence)
            gauges.sa_p2.value = 0.0;

        // SA ゲージ値を整数化 (0-3 段階)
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
        for (int i = 0; i < 6; i++)
        {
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
        if (p1_master.empty())
        {
            std::cerr << "[DriveGauge] Failed to load P1 master: " << p1_path << std::endl;
            return false;
        }

        // P2 マスター画像読み込み
        std::string p2_path = template_pack_path + "/anchor/upper_p2_full_drive.png";
        cv::Mat p2_master = cv::imread(p2_path, cv::IMREAD_GRAYSCALE);
        if (p2_master.empty())
        {
            std::cerr << "[DriveGauge] Failed to load P2 master: " << p2_path << std::endl;
            return false;
        }

        // P1 マスク生成
        if (!build_masks_from_master(p1_master,
                                     p1_outer_frame_mask_,
                                     p1_inner_masks_,
                                     p1_inner_mask_all_,
                                     p1_max_pixels_per_block_,
                                     p1_max_pixels_total_))
        {
            std::cerr << "[DriveGauge] Failed to build P1 masks" << std::endl;
            return false;
        }

        // P2 マスク生成
        if (!build_masks_from_master(p2_master,
                                     p2_outer_frame_mask_,
                                     p2_inner_masks_,
                                     p2_inner_mask_all_,
                                     p2_max_pixels_per_block_,
                                     p2_max_pixels_total_))
        {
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
        for (const auto &c : contours)
        {
            if (cv::contourArea(c) > config_.min_contour_area)
            {
                filtered.push_back(c);
            }
        }

        // 6ブロックであることを確認
        if (filtered.size() != 6)
        {
            std::cerr << "[DriveGauge] Expected 6 blocks, found " << filtered.size() << std::endl;
            return false;
        }

        // X座標でソート (左→右)
        std::sort(filtered.begin(), filtered.end(),
                  [](const std::vector<cv::Point> &a, const std::vector<cv::Point> &b)
                  {
                      return cv::boundingRect(a).x < cv::boundingRect(b).x;
                  });

        // 外枠マスク生成 (枠線のみ)
        outer_frame_mask = cv::Mat::zeros(master_image.size(), CV_8UC1);
        std::vector<std::vector<cv::Point>> all_contours = filtered;
        cv::drawContours(outer_frame_mask, all_contours, -1, 255, config_.frame_thickness);

        // 内部マスク生成 (ブロック別)
        inner_mask_all = cv::Mat::zeros(master_image.size(), CV_8UC1);
        for (int i = 0; i < 6; i++)
        {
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
                                    int top_y_offset,
                                    DriveGaugeReading &out_p1,
                                    DriveGaugeReading &out_p2)
    {
        // P1/P2 結果を初期化
        out_p1 = DriveGaugeReading{};
        out_p2 = DriveGaugeReading{};

        int p1_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P1;
        int p2_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P2;
        int drive_y = hud_offset::TIMER_TOP_Y + top_y_offset + hud_offset::DRIVE_GAUGE_Y;
        int drive_w = config_.gauge_width;  // 337
        int drive_h = config_.gauge_height; // 22

        // フレーム境界チェック
        if (p1_x < 0 || p1_x + drive_w > normalized_frame.cols ||
            p2_x < 0 || p2_x + drive_w > normalized_frame.cols ||
            drive_y < 0 || drive_y + drive_h > normalized_frame.rows)
        {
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
        if (p1_outer_frame_mask_.empty() || p2_outer_frame_mask_.empty())
        {
            std::cerr << "[DriveGauge] Masks not initialized: p1_empty=" << p1_outer_frame_mask_.empty()
                      << " p2_empty=" << p2_outer_frame_mask_.empty() << std::endl;
            return;
        }

        // ステップ 2-2: バーンアウト判定 (P1/P2 別)
        cv::Mat p1_v, p2_v;
        cv::extractChannel(p1_hsv, p1_v, 2); // Vチャンネル
        cv::extractChannel(p2_hsv, p2_v, 2);

        double p1_frame_brightness = cv::mean(p1_v, p1_outer_frame_mask_)[0];
        double p2_frame_brightness = cv::mean(p2_v, p2_outer_frame_mask_)[0];

        bool p1_burnout = p1_frame_brightness < config_.burnout_frame_threshold;
        bool p2_burnout = p2_frame_brightness < config_.burnout_frame_threshold;

        out_p1.burnout = p1_burnout;
        out_p2.burnout = p2_burnout;

        // ステップ 2-3: ゲージ色マスク生成
        cv::Mat p1_gauge_mask, p2_gauge_mask;
        cv::inRange(p1_hsv, config_.gauge_hsv_min, config_.gauge_hsv_max, p1_gauge_mask);
        cv::inRange(p2_hsv, config_.gauge_hsv_min, config_.gauge_hsv_max, p2_gauge_mask);

        // ノイズ除去
        cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
        cv::morphologyEx(p1_gauge_mask, p1_gauge_mask, cv::MORPH_OPEN, kernel);
        cv::morphologyEx(p2_gauge_mask, p2_gauge_mask, cv::MORPH_OPEN, kernel);

        // ステップ 2-4: ブロック単位残量計測 (P1) - バーンアウト時でも実行 (DG をリアルタイム取得)
        {
            // オレンジ色マスクを事前計算 (オレンジゲージ用)
            cv::Mat p1_orange_mask_pre;
            cv::inRange(p1_hsv, config_.drive_hsv_min_orange, config_.drive_hsv_max_orange, p1_orange_mask_pre);
            cv::morphologyEx(p1_orange_mask_pre, p1_orange_mask_pre, cv::MORPH_OPEN, kernel);
            cv::Mat p1_orange_masked_pre;
            cv::bitwise_and(p1_orange_mask_pre, p1_inner_mask_all_, p1_orange_masked_pre);
            int p1_orange_px_pre = cv::countNonZero(p1_orange_masked_pre);
            double p1_orange_ratio_pre = p1_max_pixels_total_ > 0
                                             ? static_cast<double>(p1_orange_px_pre) / static_cast<double>(p1_max_pixels_total_)
                                             : 0.0;
            bool p1_orange_detected_pre = p1_orange_ratio_pre > 0.3;

            out_p1.total_value = 0.0;
            out_p1.filled_blocks = 0;
            for (int i = 0; i < 6; i++)
            {
                if (p1_orange_detected_pre)
                {
                    out_p1.blocks[i] = measure_block(p1_hsv, p1_inner_masks_[i], p1_max_pixels_per_block_[i],
                                                     config_.drive_hsv_min_orange, config_.drive_hsv_max_orange);
                }
                else
                {
                    out_p1.blocks[i] = measure_block(p1_hsv, p1_inner_masks_[i], p1_max_pixels_per_block_[i]);
                }
                out_p1.total_value += out_p1.blocks[i].value;
                if (out_p1.blocks[i].value > 0.95)
                {
                    out_p1.filled_blocks++;
                }
            }
            out_p1.total_value = std::clamp(out_p1.total_value, 0.0, 6.0);
        }

        // ステップ 2-4: ブロック単位残量計測 (P2) - バーンアウト時でも実行 (DG をリアルタイム取得)
        {
            // オレンジ色マスクを事前計算 (オレンジゲージ用)
            cv::Mat p2_orange_mask_pre;
            cv::inRange(p2_hsv, config_.drive_hsv_min_orange, config_.drive_hsv_max_orange, p2_orange_mask_pre);
            cv::morphologyEx(p2_orange_mask_pre, p2_orange_mask_pre, cv::MORPH_OPEN, kernel);
            cv::Mat p2_orange_masked_pre;
            cv::bitwise_and(p2_orange_mask_pre, p2_inner_mask_all_, p2_orange_masked_pre);
            int p2_orange_px_pre = cv::countNonZero(p2_orange_masked_pre);
            double p2_orange_ratio_pre = p2_max_pixels_total_ > 0
                                             ? static_cast<double>(p2_orange_px_pre) / static_cast<double>(p2_max_pixels_total_)
                                             : 0.0;
            bool p2_orange_detected_pre = p2_orange_ratio_pre > 0.3;

            out_p2.total_value = 0.0;
            out_p2.filled_blocks = 0;
            for (int i = 0; i < 6; i++)
            {
                if (p2_orange_detected_pre)
                {
                    out_p2.blocks[i] = measure_block(p2_hsv, p2_inner_masks_[i], p2_max_pixels_per_block_[i],
                                                     config_.drive_hsv_min_orange, config_.drive_hsv_max_orange);
                }
                else
                {
                    out_p2.blocks[i] = measure_block(p2_hsv, p2_inner_masks_[i], p2_max_pixels_per_block_[i]);
                }
                out_p2.total_value += out_p2.blocks[i].value;
                if (out_p2.blocks[i].value > 0.95)
                {
                    out_p2.filled_blocks++;
                }
            }
            out_p2.total_value = std::clamp(out_p2.total_value, 0.0, 6.0);
        }

        // ステップ 2-5: 時間平滑化 (P1) - バーンアウト時でも実行
        {
            for (int i = 0; i < 6; i++)
            {
                p1_history_[i].push_back(out_p1.blocks[i].value);
                if (static_cast<int>(p1_history_[i].size()) > config_.smoothing_frames)
                {
                    p1_history_[i].pop_front();
                }
                double avg = std::accumulate(p1_history_[i].begin(), p1_history_[i].end(), 0.0) /
                             static_cast<double>(p1_history_[i].size());
                out_p1.blocks[i].value = avg;
            }
            p1_total_history_.push_back(out_p1.total_value);
            if (static_cast<int>(p1_total_history_.size()) > config_.smoothing_frames)
            {
                p1_total_history_.pop_front();
            }
            out_p1.total_value = std::accumulate(p1_total_history_.begin(), p1_total_history_.end(), 0.0) /
                                 static_cast<double>(p1_total_history_.size());
            out_p1.total_value = std::clamp(out_p1.total_value, 0.0, 6.0);
        }

        // ステップ 2-5: 時間平滑化 (P2) - バーンアウト時でも実行
        {
            for (int i = 0; i < 6; i++)
            {
                p2_history_[i].push_back(out_p2.blocks[i].value);
                if (static_cast<int>(p2_history_[i].size()) > config_.smoothing_frames)
                {
                    p2_history_[i].pop_front();
                }
                double avg = std::accumulate(p2_history_[i].begin(), p2_history_[i].end(), 0.0) /
                             static_cast<double>(p2_history_[i].size());
                out_p2.blocks[i].value = avg;
            }
            p2_total_history_.push_back(out_p2.total_value);
            if (static_cast<int>(p2_total_history_.size()) > config_.smoothing_frames)
            {
                p2_total_history_.pop_front();
            }
            out_p2.total_value = std::accumulate(p2_total_history_.begin(), p2_total_history_.end(), 0.0) /
                                 static_cast<double>(p2_total_history_.size());
            out_p2.total_value = std::clamp(out_p2.total_value, 0.0, 6.0);
        }

        // ステップ 2-6: ドライブゲージ低下 (オレンジ/点滅) 判定 (P1) - バーンアウト時でも実行
        {
            cv::Mat p1_orange_mask;
            cv::inRange(p1_hsv, config_.drive_hsv_min_orange, config_.drive_hsv_max_orange, p1_orange_mask);
            cv::morphologyEx(p1_orange_mask, p1_orange_mask, cv::MORPH_OPEN, kernel);

            cv::Mat p1_orange_masked;
            cv::bitwise_and(p1_orange_mask, p1_inner_mask_all_, p1_orange_masked);
            int p1_orange_px = cv::countNonZero(p1_orange_masked);
            double p1_orange_ratio = p1_max_pixels_total_ > 0
                                         ? static_cast<double>(p1_orange_px) / static_cast<double>(p1_max_pixels_total_)
                                         : 0.0;

            // 輝度履歴を追加 (点滅検知用)
            p1_brightness_history_.push_back(p1_frame_brightness);
            if (static_cast<int>(p1_brightness_history_.size()) > config_.blink_detect_frames)
            {
                p1_brightness_history_.pop_front();
            }

            bool p1_low_blocks = out_p1.filled_blocks <= config_.low_drive_threshold_blocks;
            bool p1_orange_detected = p1_orange_ratio > 0.3; // 30%以上がオレンジ色

            bool p1_blink = false;
            if (static_cast<int>(p1_brightness_history_.size()) == config_.blink_detect_frames)
            {
                double p1_max_bright = *std::max_element(p1_brightness_history_.begin(), p1_brightness_history_.end());
                double p1_min_bright = *std::min_element(p1_brightness_history_.begin(), p1_brightness_history_.end());
                p1_blink = (p1_max_bright - p1_min_bright) > config_.blink_brightness_threshold;
            }

            out_p1.drive_low = p1_low_blocks && (p1_orange_detected || p1_blink);
        }

        // ステップ 2-6: ドライブゲージ低下 (オレンジ/点滅) 判定 (P2) - バーンアウト時でも実行
        {
            cv::Mat p2_orange_mask;
            cv::inRange(p2_hsv, config_.drive_hsv_min_orange, config_.drive_hsv_max_orange, p2_orange_mask);
            cv::morphologyEx(p2_orange_mask, p2_orange_mask, cv::MORPH_OPEN, kernel);

            cv::Mat p2_orange_masked;
            cv::bitwise_and(p2_orange_mask, p2_inner_mask_all_, p2_orange_masked);
            int p2_orange_px = cv::countNonZero(p2_orange_masked);
            double p2_orange_ratio = p2_max_pixels_total_ > 0
                                         ? static_cast<double>(p2_orange_px) / static_cast<double>(p2_max_pixels_total_)
                                         : 0.0;

            // 輝度履歴を追加 (点滅検知用)
            p2_brightness_history_.push_back(p2_frame_brightness);
            if (static_cast<int>(p2_brightness_history_.size()) > config_.blink_detect_frames)
            {
                p2_brightness_history_.pop_front();
            }

            bool p2_low_blocks = out_p2.filled_blocks <= config_.low_drive_threshold_blocks;
            bool p2_orange_detected = p2_orange_ratio > 0.3; // 30%以上がオレンジ色

            bool p2_blink = false;
            if (static_cast<int>(p2_brightness_history_.size()) == config_.blink_detect_frames)
            {
                double p2_max_bright = *std::max_element(p2_brightness_history_.begin(), p2_brightness_history_.end());
                double p2_min_bright = *std::min_element(p2_brightness_history_.begin(), p2_brightness_history_.end());
                p2_blink = (p2_max_bright - p2_min_bright) > config_.blink_brightness_threshold;
            }

            out_p2.drive_low = p2_low_blocks && (p2_orange_detected || p2_blink);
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

            BlockReading DriveGaugeDetector::measure_block(const cv::Mat &hsv_roi,
                                                           const cv::Mat &inner_mask,
                                                           int max_pixels,
                                                           const cv::Scalar &hsv_min,
                                                           const cv::Scalar &hsv_max) const
            {
                BlockReading reading{};

                // ゲージ色マスク生成 (指定 HSV 範囲)
                cv::Mat gauge_mask;
                cv::inRange(hsv_roi, hsv_min, hsv_max, gauge_mask);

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
        if (inner_rect.width <= 0 || inner_rect.height <= 0)
        {
            return contour; // 縮小不可の場合は元の輪郭を返す
        }

        // 内接矩形の4頂点を返す (簡易的な内側オフセット)
        std::vector<cv::Point> inner_contour;
        inner_contour.push_back(cv::Point(inner_rect.x, inner_rect.y));
        inner_contour.push_back(cv::Point(inner_rect.x + inner_rect.width, inner_rect.y));
        inner_contour.push_back(cv::Point(inner_rect.x + inner_rect.width, inner_rect.y + inner_rect.height));
        inner_contour.push_back(cv::Point(inner_rect.x, inner_rect.y + inner_rect.height));

        return inner_contour;
    }

    // ===== HpGaugeDetector Implementation =====

    HpGaugeDetector::HpGaugeDetector()
    {
        p1_full_pixels_ = 0;
        p2_full_pixels_ = 0;
        p1_gauge_size_ = cv::Size(0, 0);
        p2_gauge_size_ = cv::Size(0, 0);
    }

    HpGaugeDetector::~HpGaugeDetector() {}

    void HpGaugeDetector::set_config(const HpGaugeConfig &cfg)
    {
        config_ = cfg;
    }

    bool HpGaugeDetector::initialize(const std::string &template_pack_path)
    {
        // P1 マスター画像読み込み
        std::string p1_path = template_pack_path + "/anchor/upper_p1_full_hp.png";
        cv::Mat p1_master = cv::imread(p1_path, cv::IMREAD_GRAYSCALE);
        if (p1_master.empty())
        {
            std::cerr << "[HpGauge] Failed to load P1 master: " << p1_path << std::endl;
            return false;
        }

        // P2 マスター画像読み込み
        std::string p2_path = template_pack_path + "/anchor/upper_p2_full_hp.png";
        cv::Mat p2_master = cv::imread(p2_path, cv::IMREAD_GRAYSCALE);
        if (p2_master.empty())
        {
            std::cerr << "[HpGauge] Failed to load P2 master: " << p2_path << std::endl;
            return false;
        }

        p1_gauge_size_ = p1_master.size();
        p2_gauge_size_ = p2_master.size();

        // 満タン時のバー色ピクセル数を記録
        cv::Mat p1_binary, p2_binary;
        cv::threshold(p1_master, p1_binary, config_.bar_threshold, 255, cv::THRESH_BINARY);
        cv::threshold(p2_master, p2_binary, config_.bar_threshold, 255, cv::THRESH_BINARY);
        p1_full_pixels_ = cv::countNonZero(p1_binary);
        p2_full_pixels_ = cv::countNonZero(p2_binary);

        std::cout << "[HpGauge] Initialized: P1 full_pixels=" << p1_full_pixels_
                  << " P2 full_pixels=" << p2_full_pixels_ << std::endl;

        return true;
    }

    void HpGaugeDetector::detect(const cv::Mat &normalized_frame,
                                 int top_y_offset,
                                 HpGaugeReading &out_p1,
                                 HpGaugeReading &out_p2)
    {
        // 結果を初期化
        out_p1 = HpGaugeReading{};
        out_p2 = HpGaugeReading{};

        int p1_x = hud_offset::TIMER_TOP_X + hud_offset::HP_GAUGE_P1;
        int p2_x = hud_offset::TIMER_TOP_X + hud_offset::HP_GAUGE_P2;
        int hp_y = hud_offset::TIMER_TOP_Y + top_y_offset + hud_offset::HP_GAUGE_Y;
        int p1_hp_w = p1_gauge_size_.width;
        int p1_hp_h = p1_gauge_size_.height;
        int p2_hp_w = p2_gauge_size_.width;
        int p2_hp_h = p2_gauge_size_.height;

        // フレーム境界チェック
        if (p1_x < 0 || p1_x + p1_hp_w > normalized_frame.cols ||
            p2_x < 0 || p2_x + p2_hp_w > normalized_frame.cols ||
            hp_y < 0 ||
            hp_y + p1_hp_h > normalized_frame.rows ||
            hp_y + p2_hp_h > normalized_frame.rows)
        {
            std::cerr << "[HpGauge] ROI out of bounds: p1_x=" << p1_x
                      << " p2_x=" << p2_x << " hp_y=" << hp_y << std::endl;
            return;
        }

        // ROI 切り出し
        cv::Mat p1_roi = normalized_frame(cv::Rect(p1_x, hp_y, p1_hp_w, p1_hp_h));
        cv::Mat p2_roi = normalized_frame(cv::Rect(p2_x, hp_y, p2_hp_w, p2_hp_h));

        // グレースケール変換
        cv::Mat p1_gray, p2_gray;
        cv::cvtColor(p1_roi, p1_gray, cv::COLOR_BGR2GRAY);
        cv::cvtColor(p2_roi, p2_gray, cv::COLOR_BGR2GRAY);

        // 二値化 (バー色を検出)
        cv::Mat p1_bar_mask, p2_bar_mask;
        cv::threshold(p1_gray, p1_bar_mask, config_.bar_threshold, 255, cv::THRESH_BINARY);
        cv::threshold(p2_gray, p2_bar_mask, config_.bar_threshold, 255, cv::THRESH_BINARY);

        // ノイズ除去
        cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
        cv::morphologyEx(p1_bar_mask, p1_bar_mask, cv::MORPH_OPEN, kernel);
        cv::morphologyEx(p2_bar_mask, p2_bar_mask, cv::MORPH_OPEN, kernel);

        // バー色ピクセル数をカウント
        int p1_bar_px = cv::countNonZero(p1_bar_mask);
        int p2_bar_px = cv::countNonZero(p2_bar_mask);

        // 満タン時のピクセル数と比較して残率を算出
        out_p1.value = p1_full_pixels_ > 0
                           ? std::clamp(static_cast<double>(p1_bar_px) / static_cast<double>(p1_full_pixels_), 0.0, 1.0)
                           : 0.0;
        out_p2.value = p2_full_pixels_ > 0
                           ? std::clamp(static_cast<double>(p2_bar_px) / static_cast<double>(p2_full_pixels_), 0.0, 1.0)
                           : 0.0;

        // HP ゲージは増加しないため、前フレーム値より増加していたら前値を返す (誤検出抑制)
        if (p1_prev_value_ >= 0.0 && out_p1.value > p1_prev_value_)
            out_p1.value = p1_prev_value_;
        else
            p1_prev_value_ = out_p1.value;

        if (p2_prev_value_ >= 0.0 && out_p2.value > p2_prev_value_)
            out_p2.value = p2_prev_value_;
        else
            p2_prev_value_ = out_p2.value;

        // 信頼度
        out_p1.confidence = (out_p1.value > 0.0) ? 1.0 : 0.0;
        out_p2.confidence = (out_p2.value > 0.0) ? 1.0 : 0.0;

        // 遮蔽判定
        out_p1.occluded = (out_p1.value < config_.min_confidence);
        out_p2.occluded = (out_p2.value < config_.min_confidence);
    }

} // namespace st6
