#include "char_names.h"
#include "hud_offset.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;

CharNames::CharNames()
    : char_templates_loaded_(false), match_x_p1_(0), match_x_p2_(0)
{
}

void CharNames::load_templates(const std::string& template_pack_path)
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

    for (const auto& entry : fs::directory_iterator(names_dir))
    {
        if (entry.path().extension() == ".png")
        {
            cv::Mat tmpl = cv::imread(entry.path().string(), cv::IMREAD_COLOR);
            if (!tmpl.empty())
            {
                CharNameTemplate ctmpl;
                ctmpl.name = entry.path().stem().string();
                ctmpl.template_img = tmpl;
                char_templates_.push_back(std::move(ctmpl));
            }
        }
    }

    char_templates_loaded_ = true;
    std::cout << "[Scanner] Loaded " << char_templates_.size() << " character name templates" << std::endl;
}

bool CharNames::detect(const cv::Mat& frame, int top_y,
                       std::string& char_p1, std::string& char_p2,
                       double& conf_p1, double& conf_p2,
                       double confidence_threshold)
{
    if (char_templates_.empty())
    {
        return false;
    }

    // P1: left side
    int anchor_x = hud_offset::TIMER_TOP_X;
    int anchor_y = top_y;
    int char_p1_x_start = std::max(0, anchor_x + hud_offset::CHAR_NAME_P1_X);
    int char_p1_y_start = std::max(0, anchor_y + hud_offset::CHAR_NAME_Y);
    int char_p1_y_end = std::min(frame.rows, char_p1_y_start + 20);

    // P2: right side (right-aligned)
    int char_p2_y_start = char_p1_y_start;
    int char_p2_y_end = char_p1_y_end;

    std::string best_p2_name;
    double best_p2_conf = 0.0;

    match_x_p1_ = 0;
    match_x_p2_ = 0;

    for (const auto& ctmpl : char_templates_)
    {
        cv::Mat gray_tmpl;
        if (ctmpl.template_img.channels() == 3)
            cv::cvtColor(ctmpl.template_img, gray_tmpl, cv::COLOR_BGR2GRAY);
        else
            gray_tmpl = ctmpl.template_img.clone();

        // Use template width (scaled to ROI height) for dynamic ROI width
        int tmpl_w = gray_tmpl.cols;
        int tmpl_h = gray_tmpl.rows;
        int roi_h = char_p1_y_end - char_p1_y_start;
        double scale = static_cast<double>(roi_h) / static_cast<double>(tmpl_h);
        int scaled_tmpl_w = static_cast<int>(tmpl_w * scale);

        // ROI width: 192px for positioning slack, but verify match location
        // is at the expected edge so short templates (e.g. "ed") cannot
        // match within longer text (e.g. "ken")
        int roi_w = 192;

        // P1: ROI width covers template width with slack for positioning
        int char_p1_x_end = std::min(frame.cols, char_p1_x_start + roi_w);

        // P1
        cv::Mat roi_p1 = frame.rowRange(char_p1_y_start, char_p1_y_end)
                             .colRange(char_p1_x_start, char_p1_x_end);
        if (!roi_p1.empty())
        {
            cv::Mat gray_roi_p1;
            if (roi_p1.channels() == 3)
                cv::cvtColor(roi_p1, gray_roi_p1, cv::COLOR_BGR2GRAY);
            else
                gray_roi_p1 = roi_p1.clone();

            cv::Mat resized_tmpl;
            cv::resize(gray_tmpl, resized_tmpl, cv::Size(), scale, scale, cv::INTER_AREA);

            if (resized_tmpl.cols <= gray_roi_p1.cols && resized_tmpl.rows <= gray_roi_p1.rows)
            {
                cv::Mat result;
                cv::matchTemplate(gray_roi_p1, resized_tmpl, result, cv::TM_CCOEFF_NORMED);
                double min_val, max_val;
                cv::Point min_loc, max_loc;
                cv::minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

                // P1: match must be at the left edge (within 5px tolerance)
                // so short templates cannot match within longer text
                int match_x = max_loc.x;
                int expected_x = 0;
                if (std::abs(match_x - expected_x) <= 5 &&
                    max_val > conf_p1 && max_val > confidence_threshold)
                {
                    conf_p1 = max_val;
                    char_p1 = ctmpl.name;
                    match_x_p1_ = char_p1_x_start + match_x;
                }
            }
        }

        // P2: right-aligned (anchor_x + CHAR_NAME_P2_RIGHT as right-edge reference)
        // Right-aligned, so take ROI from right edge using template width
        int p2_x_end = anchor_x + hud_offset::CHAR_NAME_P2_RIGHT;
        int p2_x_start = std::max(0, p2_x_end - roi_w);

        cv::Mat roi_p2 = frame.rowRange(char_p2_y_start, char_p2_y_end)
                             .colRange(p2_x_start, p2_x_end);
        if (!roi_p2.empty())
        {
            cv::Mat gray_roi_p2;
            if (roi_p2.channels() == 3)
                cv::cvtColor(roi_p2, gray_roi_p2, cv::COLOR_BGR2GRAY);
            else
                gray_roi_p2 = roi_p2.clone();

            cv::Mat resized_tmpl;
            cv::resize(gray_tmpl, resized_tmpl, cv::Size(), scale, scale, cv::INTER_AREA);

            if (resized_tmpl.cols <= gray_roi_p2.cols && resized_tmpl.rows <= gray_roi_p2.rows)
            {
                cv::Mat result;
                cv::matchTemplate(gray_roi_p2, resized_tmpl, result, cv::TM_CCOEFF_NORMED);
                double min_val, max_val;
                cv::Point min_loc, max_loc;
                cv::minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

                // P2: match must be at the right edge (within 5px tolerance)
                // so short templates (e.g. "mai") cannot match within longer text (e.g. "manon")
                int match_right_edge = max_loc.x + resized_tmpl.cols;
                int expected_right_edge = gray_roi_p2.cols;
                if (std::abs(match_right_edge - expected_right_edge) <= 5 &&
                    max_val > best_p2_conf && max_val > confidence_threshold)
                {
                    best_p2_conf = max_val;
                    best_p2_name = ctmpl.name;
                    match_x_p2_ = p2_x_start + max_loc.x;
                }
            }
        }
    }

    if (!best_p2_name.empty())
    {
        char_p2 = best_p2_name;
        conf_p2 = best_p2_conf;
    }

    return !char_p1.empty() && !char_p2.empty();
}

std::string CharNames::match(const cv::Mat& frame, int x_start, int x_end,
                             int y_start, int y_end)
{
    if (char_templates_.empty())
        return "";

    cv::Mat roi = frame.rowRange(y_start, y_end).colRange(x_start, x_end);
    if (roi.empty())
        return "";

    cv::Mat gray_roi;
    if (roi.channels() == 3)
        cv::cvtColor(roi, gray_roi, cv::COLOR_BGR2GRAY);
    else
        gray_roi = roi.clone();

    std::string best_name;
    double best_conf = 0.0;

    for (const auto& ctmpl : char_templates_)
    {
        cv::Mat gray_tmpl;
        if (ctmpl.template_img.channels() == 3)
            cv::cvtColor(ctmpl.template_img, gray_tmpl, cv::COLOR_BGR2GRAY);
        else
            gray_tmpl = ctmpl.template_img.clone();

        // Resize template to match ROI height
        double scale = static_cast<double>(gray_roi.rows) / static_cast<double>(gray_tmpl.rows);
        cv::Mat resized_tmpl;
        cv::resize(gray_tmpl, resized_tmpl, cv::Size(), scale, scale, cv::INTER_AREA);

        if (resized_tmpl.cols > gray_roi.cols || resized_tmpl.rows > gray_roi.rows)
            continue;

        cv::Mat result;
        cv::matchTemplate(gray_roi, resized_tmpl, result, cv::TM_CCOEFF_NORMED);
        double min_val, max_val;
        cv::Point min_loc, max_loc;
        cv::minMaxLoc(result, &min_val, &max_val, &min_loc, &max_loc);

        if (max_val > best_conf && max_val > 0.10)
        {
            best_conf = max_val;
            best_name = ctmpl.name;
        }
    }

    return best_name;
}

void CharNames::save_roi_image(const cv::Mat& normalized, const std::string& out_dir,
                               const std::string& player, int frame_number,
                               int x, int y, int w, int h)
{
    cv::Rect roi(x, y, w, h);
    if (roi.x >= 0 && roi.y >= 0 &&
        roi.x + roi.width <= normalized.cols &&
        roi.y + roi.height <= normalized.rows)
    {
        std::string path = out_dir + "\\char_name_" + player + "_f" + std::to_string(frame_number) + ".png";
        cv::imwrite(path, normalized(roi));
    }
}
