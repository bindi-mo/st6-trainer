#include "sa_gauge.h"
#include "hud_offset.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <filesystem>
#include <numeric>
#include <iostream>

using namespace cv;
using namespace std;

namespace st6
{

    namespace
    {
        // 数値テンプレートのファイル名 (level -> ファイル名)
        // CA は level 4 に対応する
        const char *number_template_file(int level)
        {
            switch (level)
            {
            case 0:
                return "lower_sa_number_0.png";
            case 1:
                return "lower_sa_number_1.png";
            case 2:
                return "lower_sa_number_2.png";
            case 3:
                return "lower_sa_number_3.png";
            default:
                return "lower_sa_number_CA.png";
            }
        }
    } // namespace

    SaGaugeDetector::SaGaugeDetector()
    {
        // デフォルト設定 (OpenCV HSV: H 0-179, S 0-255, V 0-255)
        config_.sa_hsv_min_p1 = cv::Scalar(100, 50, 50); // 赤 SA ゲージ
        config_.sa_hsv_max_p1 = cv::Scalar(130, 255, 255);
        config_.sa_hsv_min_p2 = cv::Scalar(35, 80, 80); // 青 SA ゲージ
        config_.sa_hsv_max_p2 = cv::Scalar(70, 255, 255);
        config_.occluded_threshold = 10;
        config_.min_confidence = 0.3;
        config_.number_threshold = 0.85;
        config_.number_latch_frames = 3;
        config_.ca_level = 4;
        config_.number_roi_pad_x = 8;
        templates_initialized_ = false;
        reset();
    }

    SaGaugeDetector::~SaGaugeDetector() {}

    void SaGaugeDetector::set_config(const SaGaugeConfig &cfg)
    {
        config_ = cfg;
    }

    bool SaGaugeDetector::initialize(const std::string &template_pack_path)
    {
        config_.template_pack_path = template_pack_path;
        number_templates_.clear();

        namespace fs = std::filesystem;
        fs::path anchor_dir = fs::path(template_pack_path) / "anchor";
        if (!fs::exists(anchor_dir))
        {
            cerr << "[SaGauge] anchor dir not found: " << anchor_dir.string() << endl;
            templates_initialized_ = true;
            return false;
        }

        // level 0..3 と CA
        for (int level = 0; level <= 3; level++)
        {
            fs::path p = anchor_dir / number_template_file(level);
            Mat img = imread(p.string(), IMREAD_GRAYSCALE);
            if (img.empty())
            {
                cerr << "[SaGauge] Failed to load number template: " << p.string() << endl;
                continue;
            }
            if (img.type() != CV_8UC1)
                img.convertTo(img, CV_8UC1);
            number_templates_[level] = img;
        }

        // CA テンプレート
        {
            fs::path p = anchor_dir / number_template_file(config_.ca_level);
            Mat img = imread(p.string(), IMREAD_GRAYSCALE);
            if (img.empty())
            {
                cerr << "[SaGauge] Failed to load CA template: " << p.string() << endl;
            }
            else
            {
                if (img.type() != CV_8UC1)
                    img.convertTo(img, CV_8UC1);
                number_templates_[config_.ca_level] = img;
            }
        }

        templates_initialized_ = true;
        cout << "[SaGauge] Initialized: " << number_templates_.size() << " number templates" << endl;
        return !number_templates_.empty();
    }

    void SaGaugeDetector::reset()
    {
        for (int i = 0; i < 2; i++)
        {
            latch_level_[i] = 0;
            latch_count_[i] = 0;
        }
    }

    int SaGaugeDetector::read_number(const Mat &roi_gray, double &out_conf)
    {
        out_conf = 0.0;
        if (!templates_initialized_)
            return -1;

        int best_level = -1;
        double best_conf = 0.0;

        for (const auto &kv : number_templates_)
        {
            int level = kv.first;
            const Mat &tmpl = kv.second;
            if (tmpl.empty())
                continue;
            if (tmpl.cols > roi_gray.cols || tmpl.rows > roi_gray.rows)
                continue;

            Mat result;
            matchTemplate(roi_gray, tmpl, result, TM_CCOEFF_NORMED);
            double min_val, max_val;
            Point min_loc, max_loc;
            minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

            if (max_val > best_conf)
            {
                best_conf = max_val;
                best_level = level;
            }
        }

        if (best_level < 0 || best_conf < config_.number_threshold)
        {
            out_conf = best_conf;
            return -1;
        }

        out_conf = best_conf;
        return best_level;
    }

    int SaGaugeDetector::apply_latch(int player_index, int raw_level)
    {
        if (raw_level < 0)
            return latch_level_[player_index]; // 未検出時は前回値を維持

        if (raw_level == latch_level_[player_index])
        {
            latch_count_[player_index] = 0;
            return latch_level_[player_index];
        }

        // 数値は 0 から 1 ずつ増えるため、1 段階を超えるジャンプは誤検出とみなす
        int diff = raw_level - latch_level_[player_index];
        if (std::abs(diff) > 1)
        {
            latch_count_[player_index] = 0;
            return latch_level_[player_index];
        }

        latch_count_[player_index]++;
        if (latch_count_[player_index] >= config_.number_latch_frames)
        {
            latch_level_[player_index] = raw_level;
            latch_count_[player_index] = 0;
        }
        return latch_level_[player_index];
    }

    SaGaugeReading SaGaugeDetector::detect_gauge_bar(const Mat &hsv_roi,
                                                     const Scalar &hsv_min,
                                                     const Scalar &hsv_max,
                                                     int bar_height_px,
                                                     bool fill_from_right)
    {
        SaGaugeReading reading;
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

    void SaGaugeDetector::detect(const Mat &frame,
                                 int bottom_y_offset_px,
                                 SaGaugeReading &out_p1,
                                 SaGaugeReading &out_p2)
    {
        // 結果を初期化
        out_p1 = SaGaugeReading{};
        out_p2 = SaGaugeReading{};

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

        // ===== SA ゲージ =====
        // Y 位置: bottom_y_offset (キャリブレーションで検出された SA ブラケット位置)
        int sa_y = bottom_y_offset_px;
        auto [sa_ys, sa_ye] = clamp_roi_y(sa_y, sa_y + SA_GAUGE_HEIGHT);

        // SA ゲージ実位置 (canonical 1920x1080)
        int p1_sa_x_start = SA_GAUGE_P1_X;
        int p1_sa_x_end = std::min(p1_sa_x_start + SA_GAUGE_WIDTH, frame.cols);
        int p2_sa_x_start = SA_GAUGE_P2_X;
        int p2_sa_x_end = std::min(p2_sa_x_start + SA_GAUGE_WIDTH, frame.cols);

        Mat p1_sa_roi = hsv.rowRange(sa_ys, sa_ye).colRange(p1_sa_x_start, p1_sa_x_end);
        Mat p2_sa_roi = hsv.rowRange(sa_ys, sa_ye).colRange(p2_sa_x_start, p2_sa_x_end);

        // SA ゲージは 0% から 100% へ充填される
        // P1 は左→右、P2 は右→左へ伸びる
        out_p1 = detect_gauge_bar(p1_sa_roi, config_.sa_hsv_min_p1, config_.sa_hsv_max_p1, SA_GAUGE_HEIGHT, false);
        out_p2 = detect_gauge_bar(p2_sa_roi, config_.sa_hsv_min_p2, config_.sa_hsv_max_p2, SA_GAUGE_HEIGHT, true);

        // ゲージ値が閾値未満なら 0 にクランプ (ノイズ除去)
        if (out_p1.confidence < config_.min_confidence)
            out_p1.value = 0.0;
        if (out_p2.confidence < config_.min_confidence)
            out_p2.value = 0.0;

        // ===== 数値テンプレートマッチング =====
        // 数値 ROI (canonical 1920x1080): P1 x=80, P2 x=1762, y=SA_NUMBER_Y
        // SA ゲージと同じく bottom_y_offset (lower offset) で Y を調整する
        // (SA_NUMBER_Y は SA_GAUGE_Y からの相対オフセット)
        // テンプレート (76x67) と ROI が同寸だと 1px ずれで失敗するため左右にパディングする
        int num_y = bottom_y_offset_px + (hud_offset::SA_NUMBER_Y - hud_offset::SA_GAUGE_Y);
        auto [num_ys, num_ye] = clamp_roi_y(num_y, num_y + SA_NUMBER_HEIGHT);

        int pad = max(0, config_.number_roi_pad_x);
        int p1_num_x_start = max(0, SA_NUMBER_P1_X - pad);
        int p1_num_x_end = min(frame.cols, SA_NUMBER_P1_X + SA_NUMBER_WIDTH + pad);
        int p2_num_x_start = max(0, SA_NUMBER_P2_X - pad);
        int p2_num_x_end = min(frame.cols, SA_NUMBER_P2_X + SA_NUMBER_WIDTH + pad);

        int raw_p1 = -1, raw_p2 = -1;
        double num_conf_p1 = 0.0, num_conf_p2 = 0.0;
        Mat p1_num_gray, p2_num_gray;
        if (p1_num_x_end > p1_num_x_start && num_ye > num_ys)
        {
            Mat p1_num_roi = hsv.rowRange(num_ys, num_ye).colRange(p1_num_x_start, p1_num_x_end);
            if (p1_num_roi.channels() == 3)
                cvtColor(p1_num_roi, p1_num_gray, COLOR_BGR2GRAY);
            else
                p1_num_gray = p1_num_roi.clone();
            raw_p1 = read_number(p1_num_gray, num_conf_p1);
        }
        if (p2_num_x_end > p2_num_x_start && num_ye > num_ys)
        {
            Mat p2_num_roi = hsv.rowRange(num_ys, num_ye).colRange(p2_num_x_start, p2_num_x_end);
            if (p2_num_roi.channels() == 3)
                cvtColor(p2_num_roi, p2_num_gray, COLOR_BGR2GRAY);
            else
                p2_num_gray = p2_num_roi.clone();
            raw_p2 = read_number(p2_num_gray, num_conf_p2);
        }

        out_p1.number_conf = num_conf_p1;
        out_p2.number_conf = num_conf_p2;

        int level_p1 = apply_latch(0, raw_p1);
        int level_p2 = apply_latch(1, raw_p2);

        out_p1.level = level_p1;
        out_p2.level = level_p2;
        out_p1.is_ca = (level_p1 == config_.ca_level);
        out_p2.is_ca = (level_p2 == config_.ca_level);
    }

} // namespace st6