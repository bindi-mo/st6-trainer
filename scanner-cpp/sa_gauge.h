#ifndef SA_GAUGE_H
#define SA_GAUGE_H

#include "scanner_api.h"
#include <opencv2/core.hpp>
#include <map>
#include <string>

namespace st6
{

    // SA gauge ROIs in canonical 1920x1080 coordinates.
    constexpr int SA_GAUGE_P1_X = 148;
    constexpr int SA_GAUGE_P2_X = 1518;
    constexpr int SA_GAUGE_WIDTH = 252;
    constexpr int SA_GAUGE_HEIGHT = 35;
    constexpr int SA_NUMBER_P1_X = 80;
    constexpr int SA_NUMBER_P2_X = 1762;
    constexpr int SA_NUMBER_WIDTH = 76;
    constexpr int SA_NUMBER_HEIGHT = 67;

    // SAゲージ検出結果
    struct SaGaugeReading
    {
        double value;      // 0.0-1.0 (正規化済みゲージ残量 = バー充填率)
        double confidence; // 検出信頼度 (0.0-1.0)
        bool occluded;     // ゲージが遮蔽/不明瞭か
        int fill_px;       // ゲージ充填ピクセル数
        int total_px;      // ゲージ全体ピクセル数

        // 数値段階 (0/1/2/3、CA は 4)
        int level;
        bool is_ca;        // level==4 のとき true
        double number_conf; // 数値テンプレートマッチングの信頼度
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

        // 数値テンプレートマッチング設定
        std::string template_pack_path; // テンプレートパックルート
        double number_threshold;        // 数値マッチ閾値 (既定 0.85)
        int number_latch_frames;        // 数値確定に必要な連続フレーム数 (既定 3)
        int ca_level;                   // CA を表す数値 (既定 4)
        int number_roi_pad_x;           // 数値 ROI の左右拡張ピクセル (既定 8)
    };

    // SAゲージ検出器 (HSVベース + 数値テンプレートマッチング)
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

        // テンプレートパックから数値テンプレートを読み込む
        bool initialize(const std::string &template_pack_path);

        // ラウンド切り替え時に状態をリセット
        void reset();

        // フレームからSAゲージを読み取り (canonical 1920x1080 想定)
        // bottom_y_offset_px: キャリブレーション由来の lower SA バー Y 座標
        void detect(const cv::Mat &frame,
                    int bottom_y_offset_px,
                    SaGaugeReading &out_p1,
                    SaGaugeReading &out_p2);

    private:
        SaGaugeConfig config_;

        // 数値テンプレートキャッシュ (level -> グレースケール画像)
        // level: 0,1,2,3 と CA(=config_.ca_level)
        std::map<int, cv::Mat> number_templates_;
        bool templates_initialized_;

        // ラッチ用状態 (P1/P2)
        int latch_level_[2];
        int latch_count_[2];

        // 単一ゲージバーの充填率を検出
        SaGaugeReading detect_gauge_bar(const cv::Mat &hsv_roi,
                                        const cv::Scalar &hsv_min,
                                        const cv::Scalar &hsv_max,
                                        int bar_height_px,
                                        bool fill_from_right);

        // 数値 ROI からテンプレートマッチングで level を読み取る
        // 戻り値: 確定 level (0-4)、-1 は未検出
        int read_number(const cv::Mat &roi_gray, double &out_conf);

        // 数値 level をラッチして確定値を返す
        int apply_latch(int player_index, int raw_level);
    };

} // namespace st6

#endif // SA_GAUGE_H