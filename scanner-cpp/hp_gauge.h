#ifndef HP_GAUGE_H
#define HP_GAUGE_H

#include "scanner_api.h"
#include <opencv2/core.hpp>
#include <string>

namespace st6
{

    // HPゲージ検出結果 (1プレイヤー分)
    struct HpGaugeReading
    {
        double value;      // 0.0-1.0 (HP残量)
        double confidence; // 検出信頼度 (0.0-1.0)
        bool occluded;     // 遮蔽判定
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

        // ラウンド開始時や試合リセット時に呼び出し、前回フレームのHP保持値を初期状態(-1.0)に戻す
        void reset();

        // 正規化フレームからHPゲージを検出 (P1/P2 同時)
        // top_y: キャリブレーション由来の upper_timer Y 座標
        void detect(const cv::Mat &normalized_frame,
                    int top_y,
                    HpGaugeReading &out_p1,
                    HpGaugeReading &out_p2);

        // 設定を適用
        void set_config(const HpGaugeConfig &cfg);

        // 設定を取得 (外部からの上書き用)
        HpGaugeConfig &config() { return config_; }
        const HpGaugeConfig &config() const { return config_; }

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
    };

} // namespace st6

#endif // HP_GAUGE_H