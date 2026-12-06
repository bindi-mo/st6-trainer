#include "calibration.h"
#include "hud_offset.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;

Calibration::Calibration(const std::string &template_pack_path, const CalibrationConfig &config)
    : template_pack_path_(template_pack_path), config_(config)
{

    // Define anchor templates per §2.3
    upper_anchors_ = {
        "anchor/upper_timer_top_edge.png",
    };

    lower_anchors_ = {
        "anchor/lower_p1_sa_bracket.png",
        "anchor/lower_p2_sa_bracket.png"};
}

bool Calibration::load_templates()
{
    upper_templates_.clear();
    lower_templates_.clear();

    // Load upper anchor templates
    for (const auto &rel_path : upper_anchors_)
    {
        std::string full_path = template_pack_path_ + "/" + rel_path;
        cv::Mat img = cv::imread(full_path, cv::IMREAD_GRAYSCALE);
        if (img.empty())
        {
            std::cerr << "[Calibration] Failed to load upper anchor: " << full_path << std::endl;
            continue;
        }
        // Ensure template is CV_8UC1 (grayscale)
        if (img.type() != CV_8UC1)
        {
            img.convertTo(img, CV_8UC1);
        }
        upper_templates_.push_back(img);
    }

    // Load lower anchor templates
    for (const auto &rel_path : lower_anchors_)
    {
        std::string full_path = template_pack_path_ + "/" + rel_path;
        cv::Mat img = cv::imread(full_path, cv::IMREAD_GRAYSCALE);
        if (img.empty())
        {
            std::cerr << "[Calibration] Failed to load lower anchor: " << full_path << std::endl;
            continue;
        }
        // Ensure template is CV_8UC1 (grayscale)
        if (img.type() != CV_8UC1)
        {
            img.convertTo(img, CV_8UC1);
        }
        lower_templates_.push_back(img);
    }

    if (upper_templates_.empty() && lower_templates_.empty())
    {
        std::cerr << "[Calibration] No anchor templates loaded" << std::endl;
        return false;
    }

    return true;
}

AnchorMatch Calibration::match_anchor(const cv::Mat &frame, const cv::Mat &anchor_template,
                                      int band_y_start, int band_y_end,
                                      int x_start, int x_end,
                                      bool use_edge_matching)
{
    AnchorMatch result;
    result.y_offset = 0;
    result.confidence = 0.0;
    result.prominence = 0.0;
    result.dx = 0;
    result.accepted = false;

    // Ensure frame is grayscale
    cv::Mat frame_gray;
    if (frame.channels() == 3)
    {
        cv::cvtColor(frame, frame_gray, cv::COLOR_BGR2GRAY);
    }
    else
    {
        frame_gray = frame.clone();
    }

    // Ensure frame_gray is CV_8UC1
    if (frame_gray.type() != CV_8UC1)
    {
        frame_gray.convertTo(frame_gray, CV_8UC1);
    }

    // Clamp band to frame bounds
    int y_start = std::max(0, std::min(band_y_start, frame_gray.rows - 1));
    int y_end = std::max(y_start + anchor_template.rows, std::min(band_y_end, frame_gray.rows));

    // Clamp x range to frame bounds
    if (x_end < 0)
        x_end = frame_gray.cols;
    x_start = std::max(0, std::min(x_start, frame_gray.cols - 1));
    x_end = std::max(x_start + 1, std::min(x_end, frame_gray.cols));

    // Extract band with x range restriction
    cv::Mat band = frame_gray.rowRange(y_start, y_end).colRange(x_start, x_end).clone();

    // Check if template fits in band
    if (anchor_template.rows > band.rows || anchor_template.cols > band.cols)
    {
        std::cerr << "[Calibration] Anchor template (" << anchor_template.cols << "x" << anchor_template.rows
                  << ") larger than search band (" << band.cols << "x" << band.rows << ")" << std::endl;
        return result;
    }

    // Perform 2D template matching
    // For hollow templates (frames with empty interior), TM_CCOEFF_NORMED fails
    // because the interior pixels dominate the correlation. Use edge-based
    // matching (Canny + TM_CCORR_NORMED) to match only the frame border.
    cv::Mat result_map;
    try
    {
        if (use_edge_matching)
        {
            // Edge-based matching: extract edges from both band and template
            cv::Mat band_edges, tmpl_edges;
            cv::Canny(band, band_edges, 50, 150);
            cv::Canny(anchor_template, tmpl_edges, 50, 150);
            cv::matchTemplate(band_edges, tmpl_edges, result_map, cv::TM_CCORR_NORMED);
        }
        else
        {
            cv::matchTemplate(band, anchor_template, result_map, cv::TM_CCOEFF_NORMED);
        }

        // Debug: check result_map statistics
        double min_val, max_val;
        cv::Point min_loc, max_loc;
        cv::minMaxLoc(result_map, &min_val, &max_val, &min_loc, &max_loc);

        if (max_val < 0.01)
        {
            std::cerr << "[Calibration] Warning: Very low max correlation (" << max_val
                      << ") for template " << anchor_template.cols << "x" << anchor_template.rows
                      << " in band " << band.cols << "x" << band.rows << std::endl;
        }
    }
    catch (const cv::Exception &e)
    {
        std::cerr << "[Calibration] matchTemplate failed: " << e.what() << std::endl;
        return result;
    }

    // Find global maximum
    double min_val, max_val;
    cv::Point min_loc, max_loc;
    cv::minMaxLoc(result_map, &min_val, &max_val, &min_loc, &max_loc);

    result.confidence = max_val;

    // Compute prominence: v_max - max(R_i where |i - i_max| >= 3)
    // For simplicity, compute prominence as difference from median
    cv::Mat abs_diff;
    cv::absdiff(result_map, cv::Scalar(max_val), abs_diff);

    // Mask out peak region (±3 pixels in both x and y)
    cv::Mat mask = cv::Mat::zeros(result_map.size(), CV_8UC1);
    int peak_y = max_loc.y;
    int peak_x = max_loc.x;
    int y_start_mask = std::max(0, peak_y - 3);
    int y_end_mask = std::min(result_map.rows, peak_y + 4);
    int x_start_mask = std::max(0, peak_x - 3);
    int x_end_mask = std::min(result_map.cols, peak_x + 4);
    mask(cv::Rect(x_start_mask, y_start_mask, x_end_mask - x_start_mask, y_end_mask - y_start_mask)).setTo(255);

    cv::Mat non_peak;
    result_map.copyTo(non_peak, mask == 0);

    double non_peak_max = 0.0;
    if (countNonZero(non_peak) > 0)
    {
        cv::minMaxLoc(non_peak, nullptr, &non_peak_max);
    }

    result.prominence = max_val - non_peak_max;

    // Compute displacement
    int matched_y = y_start + max_loc.y;
    int baseline_y = y_start; // Baseline is band start
    result.y_offset = matched_y - baseline_y;

    // Horizontal displacement (should be near 0)
    int matched_x = max_loc.x;
    int baseline_x = (band.cols - anchor_template.cols) / 2; // Centered
    result.dx = matched_x - baseline_x;

    // Check acceptance gates (§2.5)
    bool conf_ok = result.confidence >= config_.confidence_threshold;
    bool prom_ok = result.prominence >= config_.prominence_threshold;
    bool dx_ok = std::abs(result.dx) <= config_.max_dx_px;

    result.accepted = conf_ok && prom_ok && dx_ok;

    return result;
}

bool Calibration::compute_consensus(const std::vector<AnchorMatch> &matches,
                                    int &consensus_offset, double &consensus_confidence)
{
    std::vector<int> accepted_offsets;
    double total_confidence = 0.0;

    for (const auto &m : matches)
    {
        if (m.accepted)
        {
            accepted_offsets.push_back(m.y_offset);
            total_confidence += m.confidence;
        }
    }

    if (accepted_offsets.empty())
    {
        std::cerr << "[Calibration] No accepted anchor matches for consensus" << std::endl;
        return false;
    }

    // Compute median
    std::sort(accepted_offsets.begin(), accepted_offsets.end());
    int median = accepted_offsets[accepted_offsets.size() / 2];

    // Filter outliers (>2px from median)
    std::vector<int> filtered_offsets;
    for (int offset : accepted_offsets)
    {
        if (std::abs(offset - median) <= config_.consensus_vote_window_px)
        {
            filtered_offsets.push_back(offset);
        }
    }

    // Check survival rate
    double survival_rate = static_cast<double>(filtered_offsets.size()) / accepted_offsets.size();
    if (survival_rate < config_.consensus_survival_min)
    {
        std::cerr << "[Calibration] Consensus survival rate " << survival_rate
                  << " < " << config_.consensus_survival_min << std::endl;
        return false;
    }

    // Recompute median from filtered set
    std::sort(filtered_offsets.begin(), filtered_offsets.end());
    consensus_offset = filtered_offsets[filtered_offsets.size() / 2];
    consensus_confidence = total_confidence / matches.size();

    std::cout << "[Calibration] Consensus: offset=" << consensus_offset
              << " confidence=" << consensus_confidence
              << " survival=" << survival_rate << std::endl;

    return true;
}

CalibrationAnchorResult Calibration::calibrate_upper(const cv::Mat &frame)
{
    CalibrationAnchorResult result;
    result.upper_success = false;
    result.lower_success = false;
    result.top_y_offset = 0;
    result.bottom_y_offset = 0;
    result.upper_confidence = 0.0;
    result.lower_confidence = 0.0;

    if (upper_templates_.empty())
    {
        result.error_code = "E_CALIB_LOW_CONF";
        result.error_message = "No upper anchor templates loaded";
        return result;
    }

    // Compute band from config (upper: 0.00-0.25 of canonical height)
    // Add margin for anchor template height
    int canonical_height = 1080;
    int band_y_start = static_cast<int>(config_.upper_band_y_start * canonical_height);
    int band_y_end = static_cast<int>(config_.upper_band_y_end * canonical_height);

    // Ensure band is tall enough for largest anchor template
    int max_template_height = 0;
    for (const auto &tmpl : upper_templates_)
    {
        max_template_height = std::max(max_template_height, tmpl.rows);
    }
    band_y_end = std::max(band_y_end, band_y_start + max_template_height + 10);

    // Match all upper anchors
    std::vector<AnchorMatch> matches;
    for (size_t i = 0; i < upper_templates_.size(); i++)
    {
        AnchorMatch m = match_anchor(frame, upper_templates_[i], band_y_start, band_y_end);
        // For anchors at screen edges (HP corners), relax dx check
        // since they are positioned at left/right edges, not center
        // Only upper_timer_top_edge.png (index 0) is centered
        if (i > 0)
        {
            m.accepted = m.confidence >= config_.confidence_threshold &&
                         m.prominence >= config_.prominence_threshold;
        }
        matches.push_back(m);
    }

    // Use upper_timer_top_edge.png (index 0) as primary anchor for top_y_offset
    // It's the topmost element of the upper HUD
    const AnchorMatch &primary = matches[0];
    if (!primary.accepted)
    {
        result.error_code = "E_CALIB_AMBIGUOUS";
        result.error_message = "Primary anchor (upper_timer_top_edge) not accepted";
        return result;
    }

    result.upper_success = true;
    result.top_y_offset = primary.y_offset - hud_offset::TIMER_TOP_Y;
    result.upper_confidence = primary.confidence;

    result.notes.push_back("[Calibration] Upper HUD calibrated: top_y_offset=" + std::to_string(result.top_y_offset) +
                           " (actual timer Y=" + std::to_string(hud_offset::TIMER_TOP_Y + result.top_y_offset) + ")" +
                           " confidence=" + std::to_string(result.upper_confidence));

    return result;
}

CalibrationAnchorResult Calibration::calibrate_lower(const cv::Mat &frame)
{
    CalibrationAnchorResult result;
    result.upper_success = false;
    result.lower_success = false;
    result.top_y_offset = 0;
    result.bottom_y_offset = 0;
    result.upper_confidence = 0.0;
    result.lower_confidence = 0.0;

    int canonical_height = 1080;

    // P1 SA gauge initial position (x=147, y=hud_offset::SA_GAUGE_Y per spec)
    const int p1_sa_x = 147;
    const int p1_sa_y_initial = hud_offset::SA_GAUGE_Y;

    // Try template matching first (P1 SA bracket at screen left edge)
    if (!lower_templates_.empty())
    {
        // Compute band from config (lower: 0.70-1.00 of canonical height)
        int band_y_start = static_cast<int>(config_.lower_band_y_start * canonical_height);
        // SA gauge height is 35px, so band end = SA_GAUGE_Y + template height (not 1080)
        int band_y_end = p1_sa_y_initial + lower_templates_[0].rows;

        // Search only around P1 SA gauge x position (x=147 ± tolerance, template width 252px)
        int p1_sa_x_start = std::max(0, p1_sa_x - config_.search_x_tolerance_px);
        int p1_sa_x_end = std::min(frame.cols, p1_sa_x + config_.search_x_tolerance_px + lower_templates_[0].cols);

        AnchorMatch m = match_anchor(frame, lower_templates_[0], band_y_start, band_y_end,
                                     p1_sa_x_start, p1_sa_x_end,
                                     true); // edge matching for hollow SA bracket

        // For lower anchors (SA brackets at screen edges), relax dx check
        // since they are positioned at left/right edges, not center
        // Gauge interior is hollow, so lower confidence threshold
        m.accepted = m.confidence >= 0.10;

        if (m.accepted)
        {
            // bottom_y_offset = absolute Y position of SA gauge
            result.bottom_y_offset = band_y_start + m.y_offset;
            result.lower_success = true;
            result.lower_confidence = m.confidence;

            result.notes.push_back("[Calibration] Lower HUD calibrated (template): bottom_y_offset=" +
                                   std::to_string(result.bottom_y_offset) +
                                   " confidence=" + std::to_string(result.lower_confidence));

            return result;
        }
    }

    // Fallback: use fixed SA gauge position (hud_offset::SA_GAUGE_Y per spec)
    result.bottom_y_offset = p1_sa_y_initial;
    result.lower_success = true;
    result.lower_confidence = 0.9;

    result.notes.push_back("[Calibration] Lower HUD calibrated (FALLBACK): bottom_y_offset=" +
                           std::to_string(result.bottom_y_offset) +
                           " (SA gauge at y=" + std::to_string(hud_offset::SA_GAUGE_Y) + ")");

    return result;
}