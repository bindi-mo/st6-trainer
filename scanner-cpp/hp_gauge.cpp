#include "hp_gauge.h"
#include "hud_offset.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <iostream>
#include <vector>

using namespace cv;
using namespace std;

namespace st6
{
    namespace
    {
        // キャリブレーション済みパラメータ（P1 / P2 個別に初期化時に自動最適化）
        struct GaugeCalibParams
        {
            bool calibrated = false;
            float skew_slope = 0.58f;      // 自動探索された平行四辺形の傾き
            double full_start_x = 0.0;     // 満タン時の左端枠線中心（サブピクセル）
            double full_end_x = 0.0;       // 満タン時の右端枠線中心（サブピクセル）
            double calib_scale = 1.0;      // 満タン出力を厳密に 1.0 に合わせる反復補正係数
        };

        GaugeCalibParams g_p1_calib;
        GaugeCalibParams g_p2_calib;

        // 指定した傾き slope でグレースケール画像のシアリング縦平均プロファイルを作成
        std::vector<float> compute_sheared_profile(const cv::Mat &gray, float slope)
        {
            int h = gray.rows;
            int w = gray.cols;
            int max_shift = static_cast<int>(h * slope) + 2;
            int prof_w = w - max_shift;
            if (prof_w <= 20) return {};

            std::vector<float> lum(prof_w, 0.0f);
            for (int x = 0; x < prof_w; ++x)
            {
                float sum = 0.0f;
                for (int y = 0; y < h; ++y)
                {
                    int sx = x + static_cast<int>(y * slope + 0.5f);
                    sum += static_cast<float>(gray.at<uchar>(y, sx));
                }
                lum[x] = sum / static_cast<float>(h);
            }
            return lum;
        }

        // ピーク付近のサブピクセル重心位置（放物線/重み付き平均）を算出
        double refine_peak_subpixel(const std::vector<float> &lum, int peak_x)
        {
            if (peak_x <= 1 || peak_x >= static_cast<int>(lum.size()) - 2)
                return static_cast<double>(peak_x);

            double num = 0.0;
            double den = 0.0;
            float base = std::min(lum[peak_x - 2], lum[peak_x + 2]);
            for (int dx = -2; dx <= 2; ++dx)
            {
                double w = std::max(0.0f, lum[peak_x + dx] - base);
                num += (peak_x + dx) * w;
                den += w;
            }
            return (den > 1e-5) ? (num / den) : static_cast<double>(peak_x);
        }

        // 満タンマスター画像から最適な傾き・枠線位置・補正係数を反復探索してキャリブレーションする
        GaugeCalibParams calibrate_from_master(const cv::Mat &master_bgr, bool flip_horizontal)
        {
            GaugeCalibParams params;
            if (master_bgr.empty()) return params;

            cv::Mat work = master_bgr;
            if (flip_horizontal)
            {
                cv::flip(master_bgr, work, 1);
            }

            int hp_h = work.rows;
            int border_pad_y = std::max(3, hp_h / 5);
            int inner_h = std::max(1, hp_h - 2 * border_pad_y);
            cv::Mat roi = work(cv::Rect(0, border_pad_y, work.cols, inner_h));

            cv::Mat gray;
            cv::cvtColor(roi, gray, cv::COLOR_BGR2GRAY);

            // 1. 傾き slope の全探索（0.40 〜 0.85 を 0.002 刻みで探索）
            //    左端と右端の白い外枠線が最も鋭く高いピークになる角度を見つける
            float best_slope = 0.58f;
            float best_edge_sharpness = -1.0f;

            for (float s = 0.40f; s <= 0.85f; s += 0.002f)
            {
                auto lum = compute_sheared_profile(gray, s);
                if (lum.empty()) continue;

                int pw = static_cast<int>(lum.size());
                float left_peak = 0.0f;
                for (int x = 0; x < pw / 5; ++x)
                    left_peak = std::max(left_peak, lum[x]);

                float right_peak = 0.0f;
                for (int x = pw * 4 / 5; x < pw; ++x)
                    right_peak = std::max(right_peak, lum[x]);

                float score = left_peak + right_peak;
                if (score > best_edge_sharpness)
                {
                    best_edge_sharpness = score;
                    best_slope = s;
                }
            }

            params.skew_slope = best_slope;
            auto lum = compute_sheared_profile(gray, best_slope);
            if (lum.empty()) return params;

            int pw = static_cast<int>(lum.size());

            // 2. 満タン時の左端枠線ピーク・右端枠線ピークをサブピクセル精度で取得
            int left_idx = 0;
            for (int x = 1; x < pw / 5; ++x)
            {
                if (lum[x] > lum[left_idx]) left_idx = x;
            }
            int right_idx = pw - 1;
            for (int x = pw * 4 / 5; x < pw; ++x)
            {
                if (lum[x] > lum[right_idx]) right_idx = x;
            }

            params.full_start_x = refine_peak_subpixel(lum, left_idx);
            params.full_end_x = refine_peak_subpixel(lum, right_idx);

            // 3. マスター画像自身に対して評価を行い、出力が 1.000000 になるまで補正係数を反復収束
            double raw_span = params.full_end_x - params.full_start_x;
            if (raw_span > 20.0)
            {
                params.calib_scale = 1.0;
                for (int iter = 0; iter < 50; ++iter)
                {
                    double measured = ((params.full_end_x - params.full_start_x) / raw_span) * params.calib_scale;
                    double err = 1.0 - measured;
                    if (std::abs(err) < 1e-7) break;
                    params.calib_scale += err * 0.5;
                }
                params.calibrated = true;
            }

            return params;
        }
    } // namespace

    HpGaugeDetector::HpGaugeDetector()
    {
        p1_gauge_size_ = cv::Size(0, 0);
        p2_gauge_size_ = cv::Size(0, 0);
        p1_prev_value_ = -1.0;
        p2_prev_value_ = -1.0;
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
        // P1 マスター画像読み込み（サイズ取得用）
        std::string p1_path = template_pack_path + "/anchor/upper_p1_full_hp.png";
        cv::Mat p1_master = cv::imread(p1_path, cv::IMREAD_COLOR);
        if (p1_master.empty())
        {
            std::cerr << "[HpGauge] Failed to load P1 master: " << p1_path << std::endl;
            return false;
        }

        // P2 マスター画像読み込み（サイズ取得用）
        std::string p2_path = template_pack_path + "/anchor/upper_p2_full_hp.png";
        cv::Mat p2_master = cv::imread(p2_path, cv::IMREAD_COLOR);
        if (p2_master.empty())
        {
            std::cerr << "[HpGauge] Failed to load P2 master: " << p2_path << std::endl;
            return false;
        }

        p1_gauge_size_ = p1_master.size();
        p2_gauge_size_ = p2_master.size();

        // マスター画像から最適な傾き・枠線基準位置を自動キャリブレーション
        g_p1_calib = calibrate_from_master(p1_master, false);
        g_p2_calib = calibrate_from_master(p2_master, true);

        std::cout << "[HpGauge] Initialized: P1 size=" << p1_gauge_size_
                  << " (slope=" << g_p1_calib.skew_slope
                  << ", span=" << (g_p1_calib.full_end_x - g_p1_calib.full_start_x) << ")"
                  << " P2 size=" << p2_gauge_size_
                  << " (slope=" << g_p2_calib.skew_slope
                  << ", span=" << (g_p2_calib.full_end_x - g_p2_calib.full_start_x) << ")"
                  << std::endl;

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

        // 上下の白枠線を除外するために上下だけパディングを入れる
        // 左右は平行四辺形の傾き分を考慮してそのまま取得する
        int border_pad_y = std::max(3, p1_hp_h / 5);
        int p1_inner_h = std::max(1, p1_hp_h - 2 * border_pad_y);
        int p2_inner_h = std::max(1, p2_hp_h - 2 * border_pad_y);

        cv::Mat p1_roi = normalized_frame(cv::Rect(p1_x, hp_y + border_pad_y, p1_hp_w, p1_inner_h));
        cv::Mat p2_roi = normalized_frame(cv::Rect(p2_x, hp_y + border_pad_y, p2_hp_w, p2_inner_h));

        // 色を使わないグレースケール＋傾き補正（シアリング）エッジ検出ロジック
        // 初期化時にマスター画像から自動探索した斜め傾き(skew_slope)と枠線基準位置(full_start_x, full_end_x)を使用
        auto process_roi = [&](const cv::Mat& roi, const GaugeCalibParams& calib) -> double {
            if (roi.empty() || roi.cols < 20 || roi.rows < 3) return -1.0;

            // 1. グレースケール変換（色情報を完全に破棄）
            cv::Mat gray;
            cv::cvtColor(roi, gray, cv::COLOR_BGR2GRAY);

            // 2. キャリブレーション済み傾きで縦方向の平均輝度プロファイル lum[x] を作成
            std::vector<float> lum = compute_sheared_profile(gray, calib.skew_slope);
            int prof_w = static_cast<int>(lum.size());
            if (prof_w <= 20) return -1.0;

            // 3. 基準となる左右端位置の決定（キャリブレーション済みならそのサブピクセル位置を使用）
            double base_start_x = 0.0;
            double base_end_x = static_cast<double>(prof_w - 1);

            if (calib.calibrated && calib.full_end_x < prof_w)
            {
                base_start_x = calib.full_start_x;
                base_end_x = calib.full_end_x;
            }
            else
            {
                int vs = 0;
                while (vs < prof_w / 4 && lum[vs] > 140.0f) vs++;
                int ve = prof_w - 1;
                while (ve > prof_w * 3 / 4 && lum[ve] > 140.0f) ve--;
                base_start_x = static_cast<double>(vs);
                base_end_x = static_cast<double>(ve);
            }

            double effective_w = base_end_x - base_start_x;
            if (effective_w <= 20.0) return -1.0;

            // 4. ゲージ内部の「白い斜め境界線」を探索
            //    満タン時の左端枠線(base_start_x)と区別するため、枠線幅ぶん内側(+6px)から探索開始
            int search_begin = static_cast<int>(base_start_x + 6.0);
            int search_end = static_cast<int>(base_end_x - 6.0);
            float detected_prominence = 0.0f;
            int detected_peak_x = -1;

            for (int x = search_begin; x <= search_end; ++x)
            {
                int l_idx = std::max(0, x - 8);
                int r_idx = std::min(prof_w - 1, x + 8);
                float base_lum = 0.5f * (lum[l_idx] + lum[r_idx]);
                float prominence = lum[x] - base_lum;

                int near_l = std::max(0, x - 4);
                bool is_sharp_line = (lum[x] - lum[near_l]) > 25.0f;

                if (prominence > 40.0f && lum[x] > 135.0f && is_sharp_line)
                {
                    if (x + 1 <= search_end && lum[x] >= lum[x + 1])
                    {
                        detected_prominence = prominence;
                        detected_peak_x = x;
                    }
                }
            }

            // 明確な白い境界線ピークが見つかった場合 -> 減少中（1%〜99%）
            if (detected_peak_x >= 0 && detected_prominence > 40.0f)
            {
                double subpixel_peak = refine_peak_subpixel(lum, detected_peak_x);
                double fill_ratio = ((base_end_x - subpixel_peak) / effective_w) * calib.calib_scale;
                return std::clamp(fill_ratio, 0.0, 1.0);
            }

            // 5. 途中に境界線がない場合：満タン（100%）か 0%（または遮蔽）を輝度分布で判定
            int vs_i = std::max(0, static_cast<int>(base_start_x + 4.0));
            int ve_i = std::min(prof_w - 1, static_cast<int>(base_end_x - 4.0));
            int inner_w = std::max(1, ve_i - vs_i);
            int side_w = std::max(8, inner_w / 6);

            float left_avg = 0.0f, right_avg = 0.0f, total_avg = 0.0f;
            for (int x = vs_i; x < std::min(prof_w, vs_i + side_w); ++x) left_avg += lum[x];
            left_avg /= side_w;

            for (int x = std::max(0, ve_i - side_w + 1); x <= ve_i; ++x) right_avg += lum[x];
            right_avg /= side_w;

            for (int x = vs_i; x <= ve_i; ++x) total_avg += lum[x];
            total_avg /= inner_w;

            // 画面暗転・演出遮蔽チェック
            if (total_avg < 15.0f) {
                return -1.0;
            }

            // 満タン時（P1/P2問わず）は途中に境界線がなく、右端側（タイマー側）が明るい
            if (right_avg > 55.0f && right_avg > left_avg + 10.0f) {
                return std::clamp(1.0 * calib.calib_scale, 0.0, 1.0);
            }

            // 境界線がなく右端も暗い場合は HP 0%
            return 0.0;
        };

        // P1処理（左から右へ充填、右から左へ減少）
        double p1_value = process_roi(p1_roi, g_p1_calib);

        // P2処理（右から左へ充填、左から右へ減少） - 左右反転して同じロジックを適用
        cv::Mat p2_roi_flipped;
        cv::flip(p2_roi, p2_roi_flipped, 1);
        double p2_value = process_roi(p2_roi_flipped, g_p2_calib);

        // 検出結果を生データとしてそのまま出力（後段のデータ分析で平滑化・補正を行う前提）
        // 検出不能（暗転・遮蔽など）のときのみ前回値をフォールバックとして使用
        if (p1_value < 0.0) {
            out_p1.value = (p1_prev_value_ >= 0.0) ? p1_prev_value_ : 1.0;
            out_p1.confidence = 0.0;
        } else {
            out_p1.value = p1_value;
            out_p1.confidence = 1.0;
            p1_prev_value_ = p1_value;
        }

        if (p2_value < 0.0) {
            out_p2.value = (p2_prev_value_ >= 0.0) ? p2_prev_value_ : 1.0;
            out_p2.confidence = 0.0;
        } else {
            out_p2.value = p2_value;
            out_p2.confidence = 1.0;
            p2_prev_value_ = p2_value;
        }

        // 遮蔽判定
        out_p1.occluded = (out_p1.confidence < config_.min_confidence);
        out_p2.occluded = (out_p2.confidence < config_.min_confidence);
    }

} // namespace st6