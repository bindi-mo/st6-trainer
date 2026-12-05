#ifndef SA_GAUGE_H
#define SA_GAUGE_H

#include "scanner_api.h"
#include <opencv2/core.hpp>

namespace st6
{

    // SA gauge ROIs in canonical 1920x1080 coordinates.
    constexpr int SA_GAUGE_P1_X = 148;
    constexpr int SA_GAUGE_P2_X = 1518;
    constexpr int SA_GAUGE_WIDTH = 252;
    constexpr int SA_GAUGE_HEIGHT = 35;

    // SAゲージ検出結果
    struct SaGaugeReading
    {
        double value;      // 0.0-1.0 (正規化済みゲージ残量)
        double confidence; // 検出信頼度 (0.0-1.0)
        bool occluded;     // ゲージが遮蔽/不明瞭か
        int fill_px;       // ゲージ充填ピクセル数
        int total_px;      // ゲージ全体ピクセル数
    };

    // SAゲージ設定
    struct SaGaugeConfig
    {
        // HSV 範囲 (OpenCV: H 0-179, S 0-255, V 0-255)
        cv::Scalar sa_hsv_min_p1; // SA ゲージ P1 (赤)
        cv::Scalar sa_hsv_max_p1;
        cv::Scalar sa_hsv_min_p2; // SA ゲージ P2 (青)
        cv::Scalar sa_hsv_max_p2;
        int occluded_threshold; // ゲージ遮蔽判定閾値 (ピクセル数)
        double min_confidence;  // 最小信頼度
    };

    // SAゲージ検出器 (HSVベース)
    class SaGaugeDetector
    {
    public:
        SaGaugeDetector();
        ~SaGaugeDetector();

        // 設定を適用
        void set_config(const SaGaugeConfig &cfg);

        // 設定を取得 (外部からの上書き用)
        SaGaugeConfig &config() { return config_; }
        const SaGaugeConfig &config() const { return config_; }

        // フレームからSAゲージを読み取り (canonical 1920x1080 想定)
        // bottom_y_offset_px: キャリブレーション由来の lower SA バー Y 座標
        void detect(const cv::Mat &frame,
                    int bottom_y_offset_px,
                    SaGaugeReading &out_p1,
                    SaGaugeReading &out_p2);

    private:
        SaGaugeConfig config_;

        // 単一ゲージバーの充填率を検出
        SaGaugeReading detect_gauge_bar(const cv::Mat &hsv_roi,
                                        const cv::Scalar &hsv_min,
                                        const cv::Scalar &hsv_max,
                                        int bar_height_px,
                                        bool fill_from_right);
    };

} // namespace st6

#endif // SA_GAUGE_H