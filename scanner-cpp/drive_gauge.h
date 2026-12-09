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

// Internal structure for the new algorithm's analysis result
struct GaugeAnalysisResult {
    double total_gauge;
    std::vector<double> block_ratios;
    bool is_burnout;
    bool is_occluded;
    cv::Mat debug_img;
};

// New algorithm implementation - color-independent luminance-based detection
class DriveGaugeDetectorImpl {
private:
    bool is_1p_;
    int num_blocks_;
    double last_valid_gauge_;
    std::vector<double> last_valid_ratios_;
    bool last_valid_burnout_;
    int burnout_effect_frames_left_;
    static constexpr int BURNOUT_EFFECT_DURATION = 70;

    // Percentile calculation helper
    float computePercentile(const cv::Mat& single_channel_float, double percentile) const;

public:
    DriveGaugeDetectorImpl(bool is_1p = true, int num_blocks = 6);
    GaugeAnalysisResult analyzeGauge(const cv::Mat& roi_bgr, bool debug = false);
    void resetCache(double initial_gauge = 6.0);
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
    // top_y: キャリブレーション由来の upper_timer Y 座標
    void detect(const cv::Mat &normalized_frame,
                int top_y,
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

    // ラウンド開始時等に内部状態をリセット（満タン状態に戻す）
    void reset();

private:
    // New algorithm implementation (color-independent luminance-based)
    std::unique_ptr<DriveGaugeDetectorImpl> p1_detector_;
    std::unique_ptr<DriveGaugeDetectorImpl> p2_detector_;

    DriveGaugeConfig config_;
};

} // namespace st6

#endif // DRIVE_GAUGE_H