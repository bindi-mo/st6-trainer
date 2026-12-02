#ifndef GAUGE_H
#define GAUGE_H

#include "scanner_api.h"
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <string>
#include <vector>
#include <deque>
#include <array>

namespace st6
{

    // 単一ゲージの検出結果
    struct GaugeReading
    {
        double value;        // 0.0-1.0 (正規化済みゲージ残量)
        double confidence;   // 検出信頼度 (0.0-1.0)
        bool occluded;       // ゲージが遮蔽/不明瞭か
        int fill_px;         // ゲージ充填ピクセル数
        int total_px;        // ゲージ全体ピクセル数
    };

    // ゲージ設定
    struct GaugeConfig
    {
        // HSV 範囲 (OpenCV: H 0-179, S 0-255, V 0-255)
        cv::Scalar hp_hsv_min;   // HP ゲージ (緑/黄)
        cv::Scalar hp_hsv_max;
        cv::Scalar drive_hsv_min; // Drive ゲージ
        cv::Scalar drive_hsv_max;
        cv::Scalar sa_hsv_min;   // SA ゲージ (青)
        cv::Scalar sa_hsv_max;
        int occluded_threshold;  // ゲージ遮蔽判定閾値 (ピクセル数)
        double min_confidence;   // 最小信頼度
    };

    // フレーム全体のゲージ読み取り結果
    struct FrameGauges
    {
        GaugeReading hp_p1;
        GaugeReading drive_p1;
        GaugeReading sa_p1;
        bool in_burnout_p1;
        GaugeReading hp_p2;
        GaugeReading drive_p2;
        GaugeReading sa_p2;
        bool in_burnout_p2;
    };

    // ゲージ検出器 (HSVベース)
    class GaugeDetector
    {
    public:
        GaugeDetector();
        ~GaugeDetector();

        // 設定を適用
        void set_config(const GaugeConfig &cfg);

        // フレームからゲージを読み取り (canonical 1920x1080 想定)
        // upper_roi_y: 上部 HUD バンドの Y 範囲 [start, end)
        // lower_roi_y: 下部 HUD バンドの Y 範囲 [start, end)
        FrameGauges detect(const cv::Mat &frame,
                           int upper_y_start, int upper_y_end,
                           int lower_y_start, int lower_y_end);

    private:
        GaugeConfig config_;

        // 単一ゲージバーの充填率を検出
        GaugeReading detect_gauge_bar(const cv::Mat &hsv_roi,
                                      const cv::Scalar &hsv_min,
                                      const cv::Scalar &hsv_max,
                                      int gauge_height_px);

        // バーンアウト判定 (ゲージが赤/点滅状態)
        bool detect_burnout(const cv::Mat &hsv_roi);

        // マスクから充填率を計算 (左から右への連続領域)
        double compute_fill_ratio(const cv::Mat &mask, int total_width);
    };

    // ===== Drive Gauge Detector (Mask-based, 6-block) =====

    // 単一ブロックの検出結果
    struct BlockReading
    {
        double value;        // 0.0-1.0 (ブロック内残量)
        double confidence;   // 検出信頼度 (0.0-1.0)
        bool occluded;       // 遮蔽判定
    };

    // ドライブゲージ検出結果 (1プレイヤー分)
    struct DriveGaugeReading
    {
        BlockReading blocks[6];  // ブロック1〜6 (左→右)
        double total_value;      // 0.0-6.0 (合計ドライブ残量)
        int filled_blocks;       // 完全に満タンのブロック数 (0-6)
        bool burnout;            // バーンアウト状態
    };

    // ドライブゲージ設定
    struct DriveGaugeConfig
    {
        // HSV 範囲 (オレンジ/黄色のドライブゲージ色)
        cv::Scalar gauge_hsv_min = cv::Scalar(10, 80, 80);
        cv::Scalar gauge_hsv_max = cv::Scalar(30, 255, 255);

        // バーンアウト判定閾値 (外枠マスク領域の平均輝度)
        double burnout_frame_threshold = 50.0;

        // 最小信頼度
        double min_confidence = 0.3;

        // 時間平滑化フレーム数
        int smoothing_frames = 3;

        // ゲージサイズ (テンプレート画像サイズと一致)
        int gauge_width = 337;
        int gauge_height = 22;

        // 二値化閾値
        int binarize_threshold = 100;

        // 枠線の太さ (ピクセル)
        int frame_thickness = 2;

        // 最小輪郭面積
        double min_contour_area = 50.0;

        // 遮蔽判定閾値 (ピクセル数)
        int occluded_threshold = 10;
    };

    // ドライブゲージ検出器 (マスクベース、6ブロック)
    class DriveGaugeDetector
    {
    public:
        DriveGaugeDetector();
        ~DriveGaugeDetector();

        // テンプレートパックから P1/P2 マスター画像を読み込み、マスク生成
        bool initialize(const std::string &template_pack_path);

        // 正規化フレームからドライブゲージを検出 (P1/P2 同時)
        // top_y_offset_px: キャリブレーション由来の upper_timer_top_edge Y 座標
        void detect(const cv::Mat &normalized_frame,
                    int top_y_offset_px,
                    DriveGaugeReading &out_p1,
                    DriveGaugeReading &out_p2);

        // 設定を適用
        void set_config(const DriveGaugeConfig &cfg);

    private:
        // P1/P2 別々のマスク保持
        cv::Mat p1_outer_frame_mask_;       // P1 外枠マスク
        cv::Mat p1_inner_masks_[6];         // P1 内部マスク (ブロック別)
        cv::Mat p1_inner_mask_all_;         // P1 内部マスク (全ブロック合算)
        int p1_max_pixels_per_block_[6];    // P1 ブロック別最大ピクセル数
        int p1_max_pixels_total_;           // P1 全ブロック合計最大ピクセル数

        cv::Mat p2_outer_frame_mask_;       // P2 外枠マスク
        cv::Mat p2_inner_masks_[6];         // P2 内部マスク (ブロック別)
        cv::Mat p2_inner_mask_all_;         // P2 内部マスク (全ブロック合算)
        int p2_max_pixels_per_block_[6];    // P2 ブロック別最大ピクセル数
        int p2_max_pixels_total_;           // P2 全ブロック合計最大ピクセル数

        DriveGaugeConfig config_;

        // マスク生成 (初期化時1回・P1/P2別)
        bool build_masks_from_master(const cv::Mat &master_image,
                                     cv::Mat &outer_frame_mask,
                                     cv::Mat inner_masks_[6],
                                     cv::Mat &inner_mask_all,
                                     int max_pixels_per_block_[6],
                                     int &max_pixels_total);

        // バーンアウト判定
        bool check_burnout(const cv::Mat &hsv_roi, const cv::Mat &outer_frame_mask) const;

        // ブロック単位残量計測
        BlockReading measure_block(const cv::Mat &hsv_roi,
                                   const cv::Mat &inner_mask,
                                   int max_pixels) const;

        // 輪郭を内側にオフセット (枠線分縮小)
        std::vector<cv::Point> shrink_contour(const std::vector<cv::Point> &contour,
                                              int offset_px) const;

        // 時間平滑化用バッファ (P1/P2別)
        std::array<std::deque<double>, 6> p1_history_;
        std::array<std::deque<double>, 6> p2_history_;
        std::deque<double> p1_total_history_;
        std::deque<double> p2_total_history_;
    };

} // namespace st6

#endif // GAUGE_H
