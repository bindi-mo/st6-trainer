#pragma once

#include "scanner_api.h"
#include <opencv2/core.hpp>
#include <map>
#include <string>
#include <vector>
#include <memory>

namespace st6
{

    // テンプレートマッチング結果
    struct GlyphMatch
    {
        std::string label;  // テンプレートラベル（例: "6", "LP", "L" など）
        double confidence;  // マッチング信頼度 (0.0-1.0)
        cv::Point location; // マッチ位置（ROI内座標）
    };

    // 入力履歴の1行（1フレーム分）の読み取り結果
    struct InputRow
    {
        int row_index;                      // 0-18 (19行スロット)
        std::vector<GlyphMatch> directions; // 方向キーマッチ結果
        std::vector<GlyphMatch> buttons;    // ボタンマッチ結果
        int counter_value;                  // カウンター値（-1=未検出）
        bool valid;                         // 行が有効か
    };

    // 操作系判定結果
    struct ControlTypeResult
    {
        std::string control_type; // "classic" / "modern" / ""
        double confidence;        // 判定信頼度
        bool resolved;            // 判定完了フラグ
            cv::Point location;       // アイコン検出位置（ROI内座標）
    };

    // 入力イベントセグメント（連続する同一入力をまとめたもの）
    struct InputSegment
    {
        int frame_start;
        int frame_end;
        std::string player; // "P1" / "P2"
        int round_index;
        int event_index;
        std::vector<std::string> directions;
        std::vector<std::string> buttons;
        int hold_frames;
        bool counter_clipped;
        bool hold_frames_lower_bound;
        bool time_dilation_suspected;
        bool resync_used;
        bool unknown_glyph;
        bool is_preround;
        std::vector<std::string> quality_flags;
    };

    // 入力履歴追跡器
    class InputTracker
    {
    public:
        InputTracker();
        ~InputTracker();

        // テンプレートパスを設定
        void set_template_pack_path(const std::string &path);

        // テンプレートを初期化時に1回読み込んでキャッシュする
        void init_templates();

        // 操作系（classic/modern）を判定（1回のみ実行）
                // player: "P1" または "P2" - プレイヤーごとに画面左右の領域を検索
                // anchor_pos: upper_timer_top_edge アンカーの絶対座標
                ControlTypeResult resolve_control_type(const cv::Mat &frame, double threshold, const std::string &player, const cv::Point &anchor_pos = cv::Point(0, 0));

        // 操作系を設定（resolve_control_type の結果を保存）
        void set_control_type(const std::string &player, const std::string &control_type);

        // 操作系バッジ位置オフセットを設定 (upper_timer_top_edge アンカー基準)
        void set_control_icon_offset(const std::string &player, int offset_x, int offset_y);

        // 操作系バッジ位置オフセットを取得
        cv::Point get_control_icon_offset(const std::string &player) const;

        // upper_timer_top_edge アンカー位置を設定 (絶対座標)
        void set_anchor_position(const cv::Point &pos);

        // 1フレーム分の入力履歴を読み取り
        InputRow read_input_row(const cv::Mat &frame, int row_index, const std::string &player);

        // 入力イベントセグメントを構築（状態マシンによる）
        bool build_segment(const InputRow &row, InputSegment &out);

        // 設定値
        int rows_visible = 19;
        double input_glyph_threshold = 0.92;

    private:
        std::string template_pack_path_;

        // テンプレートキャッシュ (subdir/name -> グレースケール画像)
        std::map<std::string, cv::Mat> template_cache_;
        bool templates_initialized_;

        // 操作系（プレイヤーごと）
        std::string control_type_p1_;
        std::string control_type_p2_;

        // 操作系バッジ位置オフセット (upper_timer_top_edge アンカー基準)
        cv::Point control_icon_offset_p1_;
        cv::Point control_icon_offset_p2_;
        bool control_icon_offset_set_p1_;
        bool control_icon_offset_set_p2_;

        // upper_timer_top_edge アンカー位置 (絶対座標)
        cv::Point anchor_position_;
        bool anchor_position_set_;

        // テンプレート画像を読み込み (キャッシュから取得)
        cv::Mat load_template(const std::string &subdir, const std::string &name);

        // テンプレートマッチングを実行
        std::vector<GlyphMatch> match_templates(const cv::Mat &roi,
                                                const std::string &subdir,
                                                double threshold,
                                                int max_matches);

        // 方向キーテンプレートをマッチング
        std::vector<GlyphMatch> match_directions(const cv::Mat &roi, double threshold);

        // ボタンテンプレートをマッチング（操作系に応じて classic/modern を選択）
        std::vector<GlyphMatch> match_buttons(const cv::Mat &roi, double threshold,
                                              const std::string &control_type);

        // カウンター値を読み取り（数字テンプレート使用）
        int read_counter(const cv::Mat &roi);

        // Convert image to per-pixel max channel brightness and enhance local contrast via CLAHE.
        cv::Mat toMaxChannelAndClahe(const cv::Mat& src);

        // 操作系バッジを検出 (anchor_pos: upper_timer_top_edge アンカー位置)
        ControlTypeResult detect_control_badge(const cv::Mat &frame, double threshold, const std::string &player, const cv::Point &anchor_pos);

        // 状態マシン用
        InputSegment current_segment_;
        bool segment_active_ = false;
        int event_counter_ = 0;
        int last_frame_index_ = -1;
    };

} // namespace st6
