#include "drive_gauge.h"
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

        // drive gauge empty
        std::string empty_path = template_pack_path + "/anchor/upper_dg_empty.png";
        cv::Mat empty_master = cv::imread(empty_path, cv::IMREAD_GRAYSCALE);
        if (empty_master.empty())
        {
            std::cerr << "[DriveGauge] Failed to load EMPTY master: " << empty_path << std::endl;
            return false;
        }

        empty_master.size();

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

        // バーンアウト状態を初期化
        p1_burnout_active_ = false;
        p1_burnout_frame_counter_ = 0;
        p1_burnout_gauge_value_ = 0.0;
        p2_burnout_active_ = false;
        p2_burnout_frame_counter_ = 0;
        p2_burnout_gauge_value_ = 0.0;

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
                                    int top_y_offset_px,
                                    DriveGaugeReading &out_p1,
                                    DriveGaugeReading &out_p2)
    {
        // P1/P2 結果を初期化
        out_p1 = DriveGaugeReading{};
        out_p2 = DriveGaugeReading{};

        int p1_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P1;
        int p2_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P2;
        int drive_y = hud_offset::TIMER_TOP_Y + top_y_offset_px + hud_offset::DRIVE_GAUGE_Y;
        int drive_w = config_.gauge_width;
        int drive_h = config_.gauge_height;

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

        // バーンアウト判定 (P1/P2 別)
        // 残量が 2 ブロック以下の時のみバーンアウトチェックを行う
        cv::Mat p1_v, p2_v;
        cv::extractChannel(p1_hsv, p1_v, 2); // Vチャンネル
        cv::extractChannel(p2_hsv, p2_v, 2);

        double p1_frame_brightness = cv::mean(p1_v, p1_outer_frame_mask_)[0];
        double p2_frame_brightness = cv::mean(p2_v, p2_outer_frame_mask_)[0];

        // P1 バーンアウト状態遷移 (1フェーズ: DG_EMPTY位置でバーンアウト色を検出、ゲージはDRIVE_GAUGE位置で増加)
        bool p1_burnout_detected = false;

        // バーンアウト判定用: DG_EMPTY位置 (upper_dg_empty.png の位置・サイズ 148x55)
        int p1_empty_x = hud_offset::TIMER_TOP_X - 160;
        int p1_empty_y = hud_offset::TIMER_TOP_Y + top_y_offset_px + 37;
        const int empty_w = 148;
        const int empty_h = 55;

        // バーンアウトゲージ用: DRIVE_GAUGE位置 (ドライブゲージと同じ位置・サイズ 337x22)
        int p1_gauge_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P1;
        int p1_gauge_y = hud_offset::TIMER_TOP_Y + top_y_offset_px + hud_offset::DRIVE_GAUGE_Y;

        static int p1_frame_counter = 0;
        p1_frame_counter++;
        if (p1_frame_counter >= 1145 && p1_frame_counter <= 1214)
        {
            cv::Mat empty_roi = normalized_frame(cv::Rect(p1_empty_x, p1_empty_y, empty_w, empty_h));
            if (!empty_roi.empty())
            {
                std::string filename = "C:/Users/aquab/AppData/Local/Temp/st6-trainer/burnout_debug_p1_frame_" + std::to_string(p1_frame_counter) + ".png";
                cv::imwrite(filename, empty_roi);
                std::cout << "[DriveGauge] Saved P1 burnout ROI: " << filename << std::endl;

                // HSV分析
                cv::Mat hsv_roi;
                cv::cvtColor(empty_roi, hsv_roi, cv::COLOR_BGR2HSV);
                cv::Scalar mean_hsv = cv::mean(hsv_roi);
                std::cout << "[DriveGauge] P1 Frame " << p1_frame_counter << " Mean HSV: H=" << mean_hsv[0]
                          << " S=" << mean_hsv[1] << " V=" << mean_hsv[2] << std::endl;

                // 黄色/オレンジマスクでのピクセル数
                cv::Mat yellow_mask;
                cv::inRange(hsv_roi, cv::Scalar(10, 50, 50), cv::Scalar(40, 255, 255), yellow_mask);
                int yellow_px = cv::countNonZero(yellow_mask);
                double yellow_ratio = static_cast<double>(yellow_px) / (empty_roi.cols * empty_roi.rows);
                std::cout << "[DriveGauge] P1 Frame " << p1_frame_counter << " Yellow ratio (10-40): " << yellow_ratio << std::endl;

                // より広い範囲
                cv::Mat wide_mask;
                cv::inRange(hsv_roi, cv::Scalar(5, 30, 30), cv::Scalar(50, 255, 255), wide_mask);
                int wide_px = cv::countNonZero(wide_mask);
                double wide_ratio = static_cast<double>(wide_px) / (empty_roi.cols * empty_roi.rows);
                std::cout << "[DriveGauge] P1 Frame " << p1_frame_counter << " Wide ratio (5-50): " << wide_ratio << std::endl;
            }
        }

        if (out_p1.filled_blocks <= config_.low_drive_threshold_blocks)
        {
            if (!p1_burnout_active_)
            {
                // バーンアウト未検出時: DG_EMPTY位置でバーンアウト色（黄色）を検出
                double p1_empty_max_val = 0.0;
                bool p1_empty_match = detect_burnout_color(normalized_frame,
                                                           p1_empty_x, p1_empty_y, empty_w, empty_h,
                                                           config_.burnout_template_threshold,
                                                           p1_empty_max_val);
                // デバッグ: 黄色比率を出力（2ブロック以下の時のみ）
                // std::cout << "[DriveGauge] Debug P1 burnout check at frame (top_y=" << top_y_offset_px
                //          << ") empty_x=" << p1_empty_x << " empty_y=" << p1_empty_y
                //          << " yellow_ratio=" << p1_empty_max_val << " threshold=" << config_.burnout_template_threshold << std::endl;

                if (p1_empty_match)
                {
                    p1_burnout_active_ = true;
                    p1_burnout_frame_counter_ = 0;
                    p1_burnout_gauge_value_ = 0.0;
                    p1_burnout_detected = true;
                    std::cout << "[DriveGauge] P1 BURNOUT START at frame (top_y=" << top_y_offset_px
                              << ") empty_x=" << p1_empty_x << " empty_y=" << p1_empty_y << std::endl;
                }
            }
            else
            {
                // バーンアウト中: DRIVE_GAUGE位置でテンプレートマッチング（色ベース）を継続し、ゲージ値を増加
                p1_burnout_frame_counter_++;
                double p1_gauge_max_val = 0.0;
                bool p1_gauge_match = match_burnout_template(normalized_frame,
                                                             p1_gauge_x, p1_gauge_y,
                                                             config_.burnout_template_threshold,
                                                             p1_gauge_max_val);
                if (p1_gauge_match)
                {
                    p1_burnout_gauge_value_ += 0.05; // フレームあたり 5% 増加
                    if (p1_burnout_gauge_value_ >= 1.0)
                    {
                        p1_burnout_gauge_value_ = 1.0;
                        p1_burnout_active_ = false; // 100% でバーンアウト解除
                        out_p1.total_value = 6.0;   // ドライブゲージ 6 本に回復
                        out_p1.filled_blocks = 6;
                        for (int i = 0; i < 6; i++)
                        {
                            out_p1.blocks[i].value = 1.0;
                        }
                        std::cout << "[DriveGauge] P1 BURNOUT RECOVERED at frame" << std::endl;
                    }
                }
                p1_burnout_detected = true;
            }
        }
        else
        {
            // 2 ブロック以上残っている場合はバーンアウト状態をリセット
            p1_burnout_active_ = false;
            p1_burnout_frame_counter_ = 0;
            p1_burnout_gauge_value_ = 0.0;
        }

        out_p1.burnout = p1_burnout_detected;
        out_p1.burnout_active = p1_burnout_active_;
        out_p1.burnout_frame_counter = p1_burnout_frame_counter_;
        out_p1.burnout_gauge_value = p1_burnout_gauge_value_;

        // P2 バーンアウト状態遷移 (1フェーズ: DG_EMPTY位置でバーンアウト色を検出、ゲージはDRIVE_GAUGE位置で増加)
        bool p2_burnout_detected = false;

        // バーンアウト判定用: DG_EMPTY位置 (upper_dg_empty.png の位置・サイズ 148x55)
        int p2_empty_x = hud_offset::TIMER_TOP_X + 109;
        int p2_empty_y = hud_offset::TIMER_TOP_Y + top_y_offset_px + 27;

        // バーンアウトゲージ用: DRIVE_GAUGE位置 (ドライブゲージと同じ位置・サイズ 337x22)
        int p2_gauge_x = hud_offset::TIMER_TOP_X + hud_offset::DRIVE_GAUGE_P2;
        int p2_gauge_y = hud_offset::TIMER_TOP_Y + top_y_offset_px + hud_offset::DRIVE_GAUGE_Y;

        if (out_p2.filled_blocks <= config_.low_drive_threshold_blocks)
        {
            if (!p2_burnout_active_)
            {
                // バーンアウト未検出時: DG_EMPTY位置でバーンアウト色（黄色）を検出
                double p2_empty_max_val = 0.0;
                bool p2_empty_match = detect_burnout_color(normalized_frame,
                                                           p2_empty_x, p2_empty_y, 148, 55,
                                                           config_.burnout_template_threshold,
                                                           p2_empty_max_val);
                // デバッグ: 黄色比率を出力（2ブロック以下の時のみ）
                // std::cout << "[DriveGauge] Debug P2 burnout check at frame (top_y=" << top_y_offset_px
                //          << ") empty_x=" << p2_empty_x << " empty_y=" << p2_empty_y
                //          << " yellow_ratio=" << p2_empty_max_val << " threshold=" << config_.burnout_template_threshold << std::endl;

                if (p2_empty_match)
                {
                    p2_burnout_active_ = true;
                    p2_burnout_frame_counter_ = 0;
                    p2_burnout_gauge_value_ = 0.0;
                    p2_burnout_detected = true;
                    std::cout << "[DriveGauge] P2 BURNOUT START at frame (top_y=" << top_y_offset_px
                              << ") empty_x=" << p2_empty_x << " empty_y=" << p2_empty_y << std::endl;
                }
            }
            else
            {
                // バーンアウト中: DRIVE_GAUGE位置でテンプレートマッチング（色ベース）を継続し、ゲージ値を増加
                p2_burnout_frame_counter_++;
                double p2_gauge_max_val = 0.0;
                bool p2_gauge_match = match_burnout_template(normalized_frame,
                                                             p2_gauge_x, p2_gauge_y,
                                                             config_.burnout_template_threshold,
                                                             p2_gauge_max_val);
                if (p2_gauge_match)
                {
                    p2_burnout_gauge_value_ += 0.05; // フレームあたり 5% 増加
                    if (p2_burnout_gauge_value_ >= 1.0)
                    {
                        p2_burnout_gauge_value_ = 1.0;
                        p2_burnout_active_ = false; // 100% でバーンアウト解除
                        out_p2.total_value = 6.0;   // ドライブゲージ 6 本に回復
                        out_p2.filled_blocks = 6;
                        for (int i = 0; i < 6; i++)
                        {
                            out_p2.blocks[i].value = 1.0;
                        }
                        std::cout << "[DriveGauge] P2 BURNOUT RECOVERED at frame" << std::endl;
                    }
                }
                p2_burnout_detected = true;
            }
        }
        else
        {
            // 2 ブロック以上残っている場合はバーンアウト状態をリセット
            p2_burnout_active_ = false;
            p2_burnout_frame_counter_ = 0;
            p2_burnout_gauge_value_ = 0.0;
        }

        out_p2.burnout = p2_burnout_detected;
        out_p2.burnout_active = p2_burnout_active_;
        out_p2.burnout_frame_counter = p2_burnout_frame_counter_;
        out_p2.burnout_gauge_value = p2_burnout_gauge_value_;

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

    // バーンアウト判定用: 色ベース検出 (HSV黄色/オレンジ)
    bool DriveGaugeDetector::detect_burnout_color(const cv::Mat &frame,
                                                  int x, int y, int w, int h,
                                                  double threshold, double &max_val_out) const
    {
        // ROI をフレーム境界内にクランプ
        int x_start = std::max(0, x);
        int y_start = std::max(0, y);
        int x_end = std::min(frame.cols, x + w);
        int y_end = std::min(frame.rows, y + h);

        if (x_start >= x_end || y_start >= y_end)
            return false;

        cv::Mat roi = frame(cv::Rect(x_start, y_start, x_end - x_start, y_end - y_start));
        if (roi.empty() || roi.cols < w || roi.rows < h)
            return false;

        // HSV 変換して黄色/オレンジを検出 (バーンアウト演出の色)
        cv::Mat hsv_roi;
        cv::cvtColor(roi, hsv_roi, cv::COLOR_BGR2HSV);

        // 黄色/オレンジの HSV 範囲 (OpenCV: H 0-179, S 0-255, V 0-255) - 範囲を広げる
        cv::Mat yellow_mask;
        cv::inRange(hsv_roi, cv::Scalar(10, 50, 50), cv::Scalar(40, 255, 255), yellow_mask);

        // 黄色ピクセルの割合を計算
        int total_pixels = roi.cols * roi.rows;
        int yellow_pixels = cv::countNonZero(yellow_mask);
        double yellow_ratio = total_pixels > 0 ? static_cast<double>(yellow_pixels) / static_cast<double>(total_pixels) : 0.0;

        max_val_out = yellow_ratio;
        return yellow_ratio >= threshold;
    }

    // バーンアウトゲージ用: テンプレートマッチング (既存の match_burnout_template を流用)
    bool DriveGaugeDetector::match_burnout_template(const cv::Mat &frame,
                                                    int x, int y, double threshold, double &max_val_out) const
    {
        int tmpl_w = config_.gauge_width;
        int tmpl_h = config_.gauge_height;

        // ROI をフレーム境界内にクランプ
        int x_start = std::max(0, x);
        int y_start = std::max(0, y);
        int x_end = std::min(frame.cols, x + tmpl_w);
        int y_end = std::min(frame.rows, y + tmpl_h);

        if (x_start >= x_end || y_start >= y_end)
            return false;

        cv::Mat roi = frame(cv::Rect(x_start, y_start, x_end - x_start, y_end - y_start));
        if (roi.empty() || roi.cols < tmpl_w || roi.rows < tmpl_h)
            return false;

        // HSV 変換して黄色/オレンジを検出 (テンプレートマッチングの代替として色ベースで判定)
        cv::Mat hsv_roi;
        cv::cvtColor(roi, hsv_roi, cv::COLOR_BGR2HSV);

        // 黄色/オレンジの HSV 範囲 (OpenCV: H 0-179, S 0-255, V 0-255) - 範囲を広げる
        cv::Mat yellow_mask;
        cv::inRange(hsv_roi, cv::Scalar(10, 50, 50), cv::Scalar(40, 255, 255), yellow_mask);

        // 黄色ピクセルの割合を計算
        int total_pixels = roi.cols * roi.rows;
        int yellow_pixels = cv::countNonZero(yellow_mask);
        double yellow_ratio = total_pixels > 0 ? static_cast<double>(yellow_pixels) / static_cast<double>(total_pixels) : 0.0;

        max_val_out = yellow_ratio;
        return yellow_ratio >= threshold;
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

} // namespace st6