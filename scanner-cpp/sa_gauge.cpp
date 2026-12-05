#include "sa_gauge.h"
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

    SaGaugeDetector::SaGaugeDetector()
    {
        // デフォルト設定 (OpenCV HSV: H 0-179, S 0-255, V 0-255)
        config_.sa_hsv_min_p1 = cv::Scalar(100, 50, 50); // 赤 SA ゲージ
        config_.sa_hsv_max_p1 = cv::Scalar(130, 255, 255);
        config_.sa_hsv_min_p2 = cv::Scalar(35, 80, 80); // 青 SA ゲージ
        config_.sa_hsv_max_p2 = cv::Scalar(70, 255, 255);
        config_.occluded_threshold = 10;
        config_.min_confidence = 0.3;
    }

    SaGaugeDetector::~SaGaugeDetector() {}

    void SaGaugeDetector::set_config(const SaGaugeConfig &cfg)
    {
        config_ = cfg;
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

        out_p1 = detect_gauge_bar(p1_sa_roi, config_.sa_hsv_min_p1, config_.sa_hsv_max_p1, SA_GAUGE_HEIGHT, true);
        out_p2 = detect_gauge_bar(p2_sa_roi, config_.sa_hsv_min_p2, config_.sa_hsv_max_p2, SA_GAUGE_HEIGHT, false);

        // ゲージ値が閾値未満なら 0 にクランプ (ノイズ除去)
        if (out_p1.confidence < config_.min_confidence)
            out_p1.value = 0.0;
        if (out_p2.confidence < config_.min_confidence)
            out_p2.value = 0.0;

        // SA ゲージ値を整数化 (0-3 段階)
        out_p1.value = std::round(out_p1.value * 3.0) / 3.0;
        out_p2.value = std::round(out_p2.value * 3.0) / 3.0;
    }

} // namespace st6