#ifndef CALIBRATION_H
#define CALIBRATION_H

#include <opencv2/core.hpp>
#include <string>
#include <vector>

struct CalibrationConfig {
    double upper_band_y_end;
    double lower_band_y_end;
    int search_x_tolerance_px;
    double confidence_threshold;
    double prominence_threshold;
    int max_dx_px;
    double consensus_survival_min;
    int consensus_vote_window_px;
};

struct AnchorMatch {
    int y_offset;
    double confidence;
    double prominence;
    int dx;
    bool accepted;
    cv::Point max_loc; // Correlation peak position (coordinates within band)
};

struct CalibrationAnchorResult {
    bool upper_success;
    bool lower_success;
    int top_y;
    int bottom_y;
    double upper_confidence;
    double lower_confidence;
    std::string error_code;
    std::string error_message;
    // Log during calibration (caller outputs all at once upon completion)
    std::vector<std::string> notes;
};

class Calibration {
public:
    Calibration(const std::string& template_pack_path, const CalibrationConfig& config);

    // Load anchor templates from template pack
    bool load_templates();

    // Calibrate upper HUD group (HP/Drive/Names)
    CalibrationAnchorResult calibrate_upper(const cv::Mat& frame);

    // Calibrate lower HUD group (SA/FrameMeter/ColorBars)
    CalibrationAnchorResult calibrate_lower(const cv::Mat& frame);

    // Get loaded anchor template paths
    const std::vector<std::string>& get_upper_anchors() const { return upper_anchors_; }
    const std::vector<std::string>& get_lower_anchors() const { return lower_anchors_; }

    // Check if templates are loaded
    bool is_ready() const { return !upper_templates_.empty() || !lower_templates_.empty(); }

private:
    std::string template_pack_path_;
    CalibrationConfig config_;

    std::vector<std::string> upper_anchors_;
    std::vector<std::string> lower_anchors_;
    std::vector<cv::Mat> upper_templates_;
    std::vector<cv::Mat> lower_templates_;

    // Match a single anchor template in the search band
    // use_edge_matching: whether to use edge matching (Canny + TM_CCORR_NORMED)
    AnchorMatch match_anchor(const cv::Mat& frame, const cv::Mat& anchor_template,
                            int band_y_start, int band_y_end,
                            int x_start = 0, int x_end = -1,
                            bool use_edge_matching = false);

    // Compute consensus from multiple anchor matches
    bool compute_consensus(const std::vector<AnchorMatch>& matches,
                          int& consensus_offset, double& consensus_confidence);
};

#endif // CALIBRATION_H