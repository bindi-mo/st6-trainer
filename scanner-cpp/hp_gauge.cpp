#include "hp_gauge.h"
#include "hud_offset.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <iostream>

using namespace cv;
using namespace std;

namespace st6
{

    HpGaugeDetector::HpGaugeDetector()
    {
        p1_full_pixels_ = 0;
        p2_full_pixels_ = 0;
        p1_gauge_size_ = cv::Size(0, 0);
        p2_gauge_size_ = cv::Size(0, 0);
    }

    HpGaugeDetector::~HpGaugeDetector() {}

    void HpGaugeDetector::set_config(const HpGaugeConfig &cfg)
    {
        config_ = cfg;
    }

    void HpGaugeDetector::reset()
    {
        // 前フレームのHP保持値を未検出状態(-1.0)に戻し、
        // ラウンド切り替わり等でHPが全回復した際に増加抑制フィルタでブロックされないようにする
        p1_prev_value_ = -1.0;
        p2_prev_value_ = -1.0;
    }

    bool HpGaugeDetector::initialize(const std::string &template_pack_path)
    {
        // P1 マスター画像読み込み
        std::string p1_path = template_pack_path + "/anchor/upper_p1_full_hp.png";
        cv::Mat p1_master = cv::imread(p1_path, cv::IMREAD_GRAYSCALE);
        if (p1_master.empty())
        {
            std::cerr << "[HpGauge] Failed to load P1 master: " << p1_path << std::endl;
            return false;
        }

        // P2 マスター画像読み込み
        std::string p2_path = template_pack_path + "/anchor/upper_p2_full_hp.png";
        cv::Mat p2_master = cv::imread(p2_path, cv::IMREAD_GRAYSCALE);
        if (p2_master.empty())
        {
            std::cerr << "[HpGauge] Failed to load P2 master: " << p2_path << std::endl;
            return false;
        }

        p1_gauge_size_ = p1_master.size();
        p2_gauge_size_ = p2_master.size();

        // 満タン時のバー色ピクセル数を記録
        cv::Mat p1_binary, p2_binary;
        cv::threshold(p1_master, p1_binary, config_.bar_threshold, 255, cv::THRESH_BINARY);
        cv::threshold(p2_master, p2_binary, config_.bar_threshold, 255, cv::THRESH_BINARY);
        p1_full_pixels_ = cv::countNonZero(p1_binary);
        p2_full_pixels_ = cv::countNonZero(p2_binary);

        std::cout << "[HpGauge] Initialized: P1 full_pixels=" << p1_full_pixels_
                  << " P2 full_pixels=" << p2_full_pixels_ << std::endl;

        return true;
    }

    void HpGaugeDetector::detect(const cv::Mat &normalized_frame,
                                 int top_y,
                                 HpGaugeReading &out_p1,
                                 HpGaugeReading &out_p2)
    {
        // 結果を初期化
        out_p1 = HpGaugeReading{};
        out_p2 = HpGaugeReading{};

        int p1_x = hud_offset::TIMER_TOP_X + hud_offset::HP_GAUGE_P1;
        int p2_x = hud_offset::TIMER_TOP_X + hud_offset::HP_GAUGE_P2;
        int hp_y = top_y + hud_offset::HP_GAUGE_Y;
        int p1_hp_w = p1_gauge_size_.width;
        int p1_hp_h = p1_gauge_size_.height;
        int p2_hp_w = p2_gauge_size_.width;
        int p2_hp_h = p2_gauge_size_.height;

        // フレーム境界チェック
        if (p1_x < 0 || p1_x + p1_hp_w > normalized_frame.cols ||
            p2_x < 0 || p2_x + p2_hp_w > normalized_frame.cols ||
            hp_y < 0 ||
            hp_y + p1_hp_h > normalized_frame.rows ||
            hp_y + p2_hp_h > normalized_frame.rows)
        {
            std::cerr << "[HpGauge] ROI out of bounds: p1_x=" << p1_x
                      << " p2_x=" << p2_x << " hp_y=" << hp_y << std::endl;
            return;
        }

        // ROI 切り出し
        cv::Mat p1_roi = normalized_frame(cv::Rect(p1_x, hp_y, p1_hp_w, p1_hp_h));
        cv::Mat p2_roi = normalized_frame(cv::Rect(p2_x, hp_y, p2_hp_w, p2_hp_h));

        // グレースケール変換
        cv::Mat p1_gray, p2_gray;
        cv::cvtColor(p1_roi, p1_gray, cv::COLOR_BGR2GRAY);
        cv::cvtColor(p2_roi, p2_gray, cv::COLOR_BGR2GRAY);

        // 二値化 (バー色を検出)
        cv::Mat p1_bar_mask, p2_bar_mask;
        cv::threshold(p1_gray, p1_bar_mask, config_.bar_threshold, 255, cv::THRESH_BINARY);
        cv::threshold(p2_gray, p2_bar_mask, config_.bar_threshold, 255, cv::THRESH_BINARY);

        // ノイズ除去
        cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3));
        cv::morphologyEx(p1_bar_mask, p1_bar_mask, cv::MORPH_OPEN, kernel);
        cv::morphologyEx(p2_bar_mask, p2_bar_mask, cv::MORPH_OPEN, kernel);

        // バー色ピクセル数をカウント
        int p1_bar_px = cv::countNonZero(p1_bar_mask);
        int p2_bar_px = cv::countNonZero(p2_bar_mask);

        // 満タン時のピクセル数と比較して残率を算出
        out_p1.value = p1_full_pixels_ > 0
                           ? std::clamp(static_cast<double>(p1_bar_px) / static_cast<double>(p1_full_pixels_), 0.0, 1.0)
                           : 0.0;
        out_p2.value = p2_full_pixels_ > 0
                           ? std::clamp(static_cast<double>(p2_bar_px) / static_cast<double>(p2_full_pixels_), 0.0, 1.0)
                           : 0.0;

        // HP ゲージは増加しないため、前フレーム値より増加していたら前値を返す (誤検出抑制)
        if (p1_prev_value_ >= 0.0 && out_p1.value > p1_prev_value_)
            out_p1.value = p1_prev_value_;
        else
            p1_prev_value_ = out_p1.value;

        if (p2_prev_value_ >= 0.0 && out_p2.value > p2_prev_value_)
            out_p2.value = p2_prev_value_;
        else
            p2_prev_value_ = out_p2.value;

        // 信頼度
        out_p1.confidence = (out_p1.value > 0.0) ? 1.0 : 0.0;
        out_p2.confidence = (out_p2.value > 0.0) ? 1.0 : 0.0;

        // 遮蔽判定
        out_p1.occluded = (out_p1.value < config_.min_confidence);
        out_p2.occluded = (out_p2.value < config_.min_confidence);
    }

} // namespace st6