#ifndef DRIVE_GAUGE_H
#define DRIVE_GAUGE_H

#include "scanner_api.h"
#include <opencv2/core.hpp>
#include <string>
#include <deque>
#include <array>

namespace st6
{

    // 単一ブロックの検出結果
    struct BlockReading
    {
        double value;      // 0.0-1.0 (ブロック内残量)
        double confidence; // 検出信頼度 (0.0-1.0)
        bool occluded;     // 遮蔽判定
    };

    // ドライブゲージ検出結果 (1プレイヤー分)
    struct DriveGaugeReading
    {
        BlockReading blocks[6]; // ブロック1〜6 (左→右)
        double total_value;     // 0.0-6.0 (合計ドライブ残量)
        int filled_blocks;      // 完全に満タンのブロック数 (0-6)
        bool burnout;           // バーンアウト状態
        bool drive_low;         // 2ブロック以下かつオレンジ/点滅検出時 true

        // バーンアウト状態遷移用
        bool burnout_active;        // バーンアウト中フラグ (upper_dg_empty / upper_pX_burnout 表示中)
        int burnout_frame_counter;  // バーンアウト状態フレームカウンタ
        double burnout_gauge_value; // バーンアウト中ゲージ値 (0.0-1.0)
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

        // バーンアウトテンプレートパス (upper_dg_empty.png) - 現在は色ベース検出のため未使用
        std::string burnout_empty_template_path;

        // バーンアウトゲージテンプレートパス P1 (upper_p1_burnout.png)
        std::string burnout_gauge_template_p1_path;

        // バーンアウトゲージテンプレートパス P2 (upper_p2_burnout.png)
        std::string burnout_gauge_template_p2_path;

        // テンプレートマッチング閾値 (色ベース検出の閾値として使用)
        double burnout_template_threshold = 0.30;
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

        // 設定を取得 (外部からの上書き用)
        DriveGaugeConfig &config() { return config_; }
        const DriveGaugeConfig &config() const { return config_; }

        // テンプレート画像のサイズを取得
        int get_gauge_width() const { return config_.gauge_width; }
        int get_gauge_height() const { return config_.gauge_height; }

    private:
        // P1/P2 別々のマスク保持
        cv::Mat p1_outer_frame_mask_;    // P1 外枠マスク
        cv::Mat p1_inner_masks_[6];      // P1 内部マスク (ブロック別)
        cv::Mat p1_inner_mask_all_;      // P1 内部マスク (全ブロック合算)
        int p1_max_pixels_per_block_[6]; // P1 ブロック別最大ピクセル数
        int p1_max_pixels_total_;        // P1 全ブロック合計最大ピクセル数

        cv::Mat p2_outer_frame_mask_;    // P2 外枠マスク
        cv::Mat p2_inner_masks_[6];      // P2 内部マスク (ブロック別)
        cv::Mat p2_inner_mask_all_;      // P2 内部マスク (全ブロック合算)
        int p2_max_pixels_per_block_[6]; // P2 ブロック別最大ピクセル数
        int p2_max_pixels_total_;        // P2 全ブロック合計最大ピクセル数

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

        // バーンアウト判定: 色ベース検出 (HSV黄色、DG_EMPTY位置・サイズ)
        bool detect_burnout_color(const cv::Mat &frame,
                                  int x, int y, int w, int h,
                                  double threshold, double &max_val_out) const;

        // バーンアウトゲージ継続判定: テンプレートマッチング (色ベース、DRIVE_GAUGE位置・サイズ)
        bool match_burnout_template(const cv::Mat &frame,
                                    int x, int y, double threshold, double &max_val_out) const;

        // バーンアウト状態管理 (P1/P2別)
        bool p1_burnout_active_;
        int p1_burnout_frame_counter_;
        double p1_burnout_gauge_value_;
        bool p2_burnout_active_;
        int p2_burnout_frame_counter_;
        double p2_burnout_gauge_value_;
    };

} // namespace st6

#endif // DRIVE_GAUGE_H