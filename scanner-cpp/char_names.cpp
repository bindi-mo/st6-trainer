#include "char_names.h"
#include "hud_offset.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;

CharNames::CharNames()
    : char_templates_loaded_(false), match_x_p1_(0), match_x_p2_(0)
{
}

void CharNames::load_templates(const std::string &template_pack_path)
{
    if (char_templates_loaded_)
        return;

    fs::path names_dir = fs::path(template_pack_path) / "names";
    if (!fs::exists(names_dir))
    {
        std::cout << "[Scanner] Character names directory not found: " << names_dir << std::endl;
        char_templates_loaded_ = true;
        return;
    }

    for (const auto &entry : fs::directory_iterator(names_dir))
    {
        if (entry.path().extension() != ".png")
            continue;

        cv::Mat tmpl = cv::imread(entry.path().string(), cv::IMREAD_COLOR);
        if (tmpl.empty())
            continue;

        CharNameTemplate ctmpl;
        ctmpl.name = entry.path().stem().string();
        ctmpl.template_img = tmpl;
        cv::cvtColor(tmpl, ctmpl.gray_img, cv::COLOR_BGR2GRAY);
        ctmpl.max_channel_img = to_max_channel(tmpl);
        char_templates_.push_back(std::move(ctmpl));
    }

    char_templates_loaded_ = true;
    std::cout << "[Scanner] Loaded " << char_templates_.size() << " character name templates" << std::endl;
}

cv::Mat CharNames::to_max_channel(const cv::Mat &src)
{
    if (src.empty())
        return cv::Mat();

    if (src.channels() >= 3)
    {
        std::vector<cv::Mat> ch;
        cv::split(src, ch);
        cv::Mat max_img;
        cv::max(ch[0], ch[1], max_img);
        cv::max(max_img, ch[2], max_img);
        return max_img;
    }
    return src.clone();
}

double CharNames::match_right_aligned(const cv::Mat &feat_roi_p2,
                                      const cv::Mat &feat_tmpl,
                                      double scale,
                                      int &out_match_x,
                                      int &out_right_diff)
{
    int scaled_w = static_cast<int>(std::round(feat_tmpl.cols * scale));
    int scaled_h = static_cast<int>(std::round(feat_tmpl.rows * scale));
    if (scaled_w <= 0 || scaled_h <= 0 ||
        scaled_w > feat_roi_p2.cols || scaled_h > feat_roi_p2.rows)
    {
        out_match_x = 0;
        out_right_diff = 9999;
        return -1.0;
    }

    cv::Mat resized_tmpl;
    int interp = (scale < 1.0) ? cv::INTER_AREA : cv::INTER_CUBIC;
    cv::resize(feat_tmpl, resized_tmpl, cv::Size(scaled_w, scaled_h), 0, 0, interp);

    cv::Mat result;
    cv::matchTemplate(feat_roi_p2, resized_tmpl, result, cv::TM_CCOEFF_NORMED);

    double min_val = 0.0;
    double max_val = 0.0;
    cv::Point min_loc;
    cv::Point max_loc;
    cv::minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

    int match_right_edge = max_loc.x + resized_tmpl.cols;
    out_match_x = max_loc.x;
    out_right_diff = std::abs(match_right_edge - feat_roi_p2.cols);
    return max_val;
}

void CharNames::detect_p1(const cv::Mat &frame, int char_y_start, int char_y_end,
                          double confidence_threshold,
                          std::string &out_name, double &out_conf, int &out_match_x) const
{
    constexpr int kSlackPx = 16;
    constexpr int kEdgeTolerancePx = 5;

    int roi_h = char_y_end - char_y_start;
    int x_start = std::max(0, hud_offset::TIMER_TOP_X + hud_offset::CHAR_NAME_P1_X);
    if (x_start >= frame.cols || roi_h <= 0)
        return;

    for (const auto &ctmpl : char_templates_)
    {
        const cv::Mat &gray_tmpl = ctmpl.gray_img;
        if (gray_tmpl.empty() || gray_tmpl.rows <= 0)
            continue;

        double base_scale = static_cast<double>(roi_h) / static_cast<double>(gray_tmpl.rows);
        int max_scaled_w = static_cast<int>(std::round(gray_tmpl.cols * base_scale * 1.05));
        int x_end = std::min(frame.cols, x_start + max_scaled_w + kSlackPx);
        if (x_end <= x_start)
            continue;

        cv::Mat roi = frame.rowRange(char_y_start, char_y_end).colRange(x_start, x_end);
        cv::Mat gray_roi;
        if (roi.channels() >= 3)
            cv::cvtColor(roi, gray_roi, cv::COLOR_BGR2GRAY);
        else
            gray_roi = roi;

        if (gray_tmpl.cols > gray_roi.cols || gray_tmpl.rows > gray_roi.rows)
            continue;

        cv::Mat result;
        cv::matchTemplate(gray_roi, gray_tmpl, result, cv::TM_CCOEFF_NORMED);

        double min_val = 0.0;
        double max_val = 0.0;
        cv::Point min_loc;
        cv::Point max_loc;
        cv::minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

        // Enforce left-edge alignment to prevent short names matching inside longer ones
        if (max_loc.x <= kEdgeTolerancePx &&
            max_val > out_conf && max_val > confidence_threshold)
        {
            out_conf = max_val;
            out_name = ctmpl.name;
            out_match_x = x_start + max_loc.x;
        }
    }
}

void CharNames::detect_p2(const cv::Mat &frame, int char_y_start, int char_y_end,
                          double confidence_threshold,
                          std::string &out_name, double &out_conf, int &out_match_x) const
{
    constexpr int kEdgeTolerancePx = 5;
    constexpr double kScaleFactors[] = {0.96, 1.00, 1.04};

    int roi_h = char_y_end - char_y_start;
    int x_end = std::min(frame.cols, hud_offset::TIMER_TOP_X + hud_offset::CHAR_NAME_P2_RIGHT);
    if (x_end <= 0 || roi_h <= 0)
        return;

    for (const auto &ctmpl : char_templates_)
    {
        const cv::Mat &feat_tmpl = ctmpl.max_channel_img;
        if (feat_tmpl.empty() || feat_tmpl.rows <= 0)
            continue;

        int x_start = std::max(0, x_end - feat_tmpl.cols);
        if (x_end <= x_start)
            continue;

        cv::Mat roi = frame.rowRange(char_y_start, char_y_end).colRange(x_start, x_end);
        cv::Mat feat_roi = to_max_channel(roi);
        double base_scale = static_cast<double>(roi_h) / static_cast<double>(feat_tmpl.rows);

        for (double factor : kScaleFactors)
        {
            int match_x = 0;
            int right_diff = 0;
            double score = match_right_aligned(feat_roi, feat_tmpl, base_scale * factor, match_x, right_diff);

            if (score >= 0.0 && right_diff <= kEdgeTolerancePx &&
                score > out_conf && score > confidence_threshold)
            {
                out_conf = score;
                out_name = ctmpl.name;
                out_match_x = x_start + match_x;
            }
        }
    }
}

bool CharNames::detect(const cv::Mat &frame, int top_y,
                       std::string &char_p1, std::string &char_p2,
                       double &conf_p1, double &conf_p2,
                       double confidence_threshold)
{
    char_p1.clear();
    char_p2.clear();
    conf_p1 = 0.0;
    conf_p2 = 0.0;
    match_x_p1_ = 0;
    match_x_p2_ = 0;

    if (char_templates_.empty() || frame.empty())
        return false;

    int char_y_start = std::max(0, top_y + hud_offset::CHAR_NAME_Y);
    int char_y_end = std::min(frame.rows, char_y_start + 20);
    if (char_y_end <= char_y_start)
        return false;

    detect_p1(frame, char_y_start, char_y_end, confidence_threshold, char_p1, conf_p1, match_x_p1_);
    detect_p2(frame, char_y_start, char_y_end, confidence_threshold, char_p2, conf_p2, match_x_p2_);

    return !char_p1.empty() && !char_p2.empty();
}
