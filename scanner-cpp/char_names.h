#ifndef CHAR_NAMES_H
#define CHAR_NAMES_H

#include <opencv2/core.hpp>
#include <string>
#include <vector>

struct CharNameTemplate {
    std::string name;
    cv::Mat template_img;
};

class CharNames {
public:
    CharNames();

    // Load character name templates from names/ directory
    void load_templates(const std::string& template_pack_path);

    // Detect character names for P1 and P2
    bool detect(const cv::Mat& frame, int top_y,
                std::string& char_p1, std::string& char_p2,
                double& conf_p1, double& conf_p2,
                double confidence_threshold);

    // Match a single character name in an ROI
    std::string match(const cv::Mat& frame, int x_start, int x_end,
                      int y_start, int y_end);

    // Save character name ROI image (debug)
    static void save_roi_image(const cv::Mat& normalized, const std::string& out_dir,
                               const std::string& player, int frame_number,
                               int x, int y, int w, int h);

    // Accessors for match positions (for debug save)
    int match_x_p1() const { return match_x_p1_; }
    int match_x_p2() const { return match_x_p2_; }

    // Access to templates (for debug save size lookup)
    const std::vector<CharNameTemplate>& templates() const { return char_templates_; }

    bool loaded() const { return char_templates_loaded_; }

private:
    std::vector<CharNameTemplate> char_templates_;
    bool char_templates_loaded_;
    int match_x_p1_;
    int match_x_p2_;
};

#endif // CHAR_NAMES_H
