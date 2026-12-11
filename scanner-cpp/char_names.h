#ifndef CHAR_NAMES_H
#define CHAR_NAMES_H

#include <opencv2/core.hpp>
#include <string>
#include <vector>

struct CharNameTemplate {
    std::string name;
    cv::Mat template_img;
    cv::Mat gray_img;
    cv::Mat max_channel_img;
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

    // Save character name ROI image (debug)
    static void save_roi_image(const cv::Mat& normalized, const std::string& out_dir,
                               const std::string& player, int frame_number,
                               int x, int y, int w, int h);

    int match_x_p1() const { return match_x_p1_; }
    int match_x_p2() const { return match_x_p2_; }
    const std::vector<CharNameTemplate>& templates() const { return char_templates_; }
    bool loaded() const { return char_templates_loaded_; }

private:
    static cv::Mat to_max_channel(const cv::Mat& src);
    static double match_right_aligned(const cv::Mat& feat_roi_p2,
                                      const cv::Mat& feat_tmpl,
                                      double scale,
                                      int& out_match_x,
                                      int& out_right_diff);

    void detect_p1(const cv::Mat& frame, int char_y_start, int char_y_end,
                   double confidence_threshold,
                   std::string& out_name, double& out_conf, int& out_match_x) const;

    void detect_p2(const cv::Mat& frame, int char_y_start, int char_y_end,
                   double confidence_threshold,
                   std::string& out_name, double& out_conf, int& out_match_x) const;

    std::vector<CharNameTemplate> char_templates_;
    bool char_templates_loaded_;
    int match_x_p1_;
    int match_x_p2_;
};

#endif // CHAR_NAMES_H
