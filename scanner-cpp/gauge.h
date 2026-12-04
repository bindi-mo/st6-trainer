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

    // SA gauge ROIs in canonical 1920x1080 coordinates.
    constexpr int SA_GAUGE_P1_X = 148;
    constexpr int SA_GAUGE_P2_X = 1518;
    constexpr int SA_GAUGE_WIDTH = 252;
    constexpr int SA_GAUGE_HEIGHT = 35;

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
        cv::Scalar hp_hsv_min_p1; // HP ゲージ P1 (赤)
        cv::Scalar hp_hsv_max_p1;
        cv::Scalar hp_hsv_min_p2; // HP ゲージ P2 (青)
        cv::Scalar hp_hsv_max_p2;
        cv::Scalar drive_hsv_min; // Drive ゲージ
        cv::Scalar drive_hsv_max;
        cv::Scalar sa_hsv_min_p1;   // SA ゲージ (赤)
        cv::Scalar sa_hsv_max_p1;
        cv::Scalar sa_hsv_min_p2;   // SA ゲージ (青)
        cv::Scalar sa_hsv_max_p2;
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
        bool drive_low_p1;
        GaugeReading hp_p2;
        GaugeReading drive_p2;
        GaugeReading sa_p2;
        bool in_burnout_p2;
        bool drive_low_p2;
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
        // top_y_offset_px: キャリブレーション由来の upper_timer_top_edge Y 座標 (TIMER_TOP_Yからのオフセット)
        // bottom_y_offset_px: キャリブレーション由来の lower SA バー Y 座標
        FrameGauges detect(const cv::Mat &frame,
                           int top_y_offset_px, int bottom_y_offset_px,
                           const cv::Size &hp_p1_size, const cv::Size &hp_p2_size);

    private:
        GaugeConfig config_;

        // 単一ゲージバーの充填率を検出
        GaugeReading detect_gauge_bar(const cv::Mat &hsv_roi,
                                      const cv::Scalar &hsv_min,
                                      const cv::Scalar &hsv_max,
                                      int bar_height_px,
                                      bool fill_from_right = false);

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
        bool drive_low;          // 2ブロック以下かつオレンジ/点滅検出時 true
    };

    // ドライブゲージ設定
    struct DriveGaugeConfig
    {
        // HSV 範囲 (緑/黄色のドライブゲージ色)
        cv::Scalar gauge_hsv_min = cv::Scalar(30, 60, 60);
        cv::Scalar gauge_hsv_max = cv::Scalar(75, 255, 255);

        // HSV 範囲 (オレンジ色のドライブゲージ低下色)
        cv::Scalar drive_hsv_min_orange = cv::Scalar(10, 100, 100);
        cv::Scalar drive_hsv_max_orange = cv::Scalar(25, 255, 255);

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

        // ドライブゲージ低下判定閾値 (ブロック数、2以下で低下とみなす)
        int low_drive_threshold_blocks = 2;

        // 点滅検知フレーム数
        int blink_detect_frames = 5;

        // 点滅判定輝度差閾値
        double blink_brightness_threshold = 30.0;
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
        // top_y_offset_px: キャリブレーション由来の upper_timer_top_edge Y 座標 (TIMER_TOP_Yからのオフセット)
        void detect(const cv::Mat &normalized_frame,
                    int top_y_offset_px,
                    DriveGaugeReading &out_p1,
                    DriveGaugeReading &out_p2);

        // 設定を適用
        void set_config(const DriveGaugeConfig &cfg);

        // テンプレート画像のサイズを取得
        int get_gauge_width() const { return config_.gauge_width; }
        int get_gauge_height() const { return config_.gauge_height; }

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

        // ブロック単位残量計測 (HSV 範囲指定版、オレンジ色ゲージ用)
        BlockReading measure_block(const cv::Mat &hsv_roi,
                                   const cv::Mat &inner_mask,
                                   int max_pixels,
                                   const cv::Scalar &hsv_min,
                                   const cv::Scalar &hsv_max) const;

        // 輪郭を内側にオフセット (枠線分縮小)
        std::vector<cv::Point> shrink_contour(const std::vector<cv::Point> &contour,
                                              int offset_px) const;

        // 時間平滑化用バッファ (P1/P2別)
        std::array<std::deque<double>, 6> p1_history_;
        std::array<std::deque<double>, 6> p2_history_;
        std::deque<double> p1_total_history_;
        std::deque<double> p2_total_history_;

        // 点滅検知用輝度履歴 (P1/P2別)
        std::deque<double> p1_brightness_history_;
        std::deque<double> p2_brightness_history_;
    };

    // ===== HP Gauge Detector (Frame-length based) =====

    // HPゲージ検出結果 (1プレイヤー分)
    struct HpGaugeReading
    {
        double value;        // 0.0-1.0 (HP残量)
        double confidence;   // 検出信頼度 (0.0-1.0)
        bool occluded;       // 遮蔽判定
    };

    // HPゲージ設定
    struct HpGaugeConfig
    {
        // バー検出の二値化閾値 (グレースケール)
        int bar_threshold = 100;

        // 最小信頼度
        double min_confidence = 0.3;

    };

    // HPゲージ検出器 (バー色ピクセル数ベース)
    class HpGaugeDetector
    {
    public:
        HpGaugeDetector();
        ~HpGaugeDetector();

        // テンプレートから P1/P2 マスター画像を読み込み、満タン時のピクセル数を記録
        bool initialize(const std::string &template_pack_path);

        // 正規化フレームからHPゲージを検出 (P1/P2 同時)
        // top_y_offset_px: キャリブレーション由来の upper_timer_top_edge Y 座標 (TIMER_TOP_Yからのオフセット)
        void detect(const cv::Mat &normalized_frame,
                    int top_y_offset_px,
                    HpGaugeReading &out_p1,
                    HpGaugeReading &out_p2);

        // 設定を適用
        void set_config(const HpGaugeConfig &cfg);

        // テンプレート画像のサイズを取得
        cv::Size get_p1_gauge_size() const { return p1_gauge_size_; }
        cv::Size get_p2_gauge_size() const { return p2_gauge_size_; }

    private:
        // P1/P2 別々の満タン時バー色ピクセル数
        int p1_full_pixels_;
        int p2_full_pixels_;
        cv::Size p1_gauge_size_;
        cv::Size p2_gauge_size_;

        // 前フレームの HP ゲージ値キャッシュ (HP は増加しないため、増加検出時に前値を返す)
        double p1_prev_value_ = -1.0;
        double p2_prev_value_ = -1.0;

        HpGaugeConfig config_;

        // 枠線長を測定 (左端または右端から)
        double measure_frame_length(const cv::Mat &hsv_roi,
                                    bool from_right) const;
    };

} // namespace st6

#endif // GAUGE_H
