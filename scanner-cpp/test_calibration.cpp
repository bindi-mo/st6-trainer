#include "scanner_api.h"
#include <iostream>
#include <string>

/**
 * test_calibration.cpp - Calibration test for the st6_scanner library.
 *
 * Purpose: Verifies anchor-based HUD calibration works correctly. Opens a
 * video, scans for round start, and checks that calibration completes with
 * detected character names and control types for both players.
 *
 * Usage (from scanner-cpp/ directory):
 *   .\build\Release\test_calibration.exe <template_pack_path> <video_path>
 */
// Global state for callbacks (avoid lambda capture issues with C function pointers)
static int g_frame_count = 0;
static bool g_calibration_seen = false;
static bool g_round_start_seen = false;

static void on_frame_cb(const FrameTelemetryNew *tel, const InputEventNew *inp, const MoveEventNew *mov, void *ctx)
{
    g_frame_count++;
}

static void on_round_start_cb(int round_index, const CalibrationResult *calib, void *ctx)
{
    g_round_start_seen = true;
    if (calib && calib->calibration_done)
    {
        g_calibration_seen = true;
        std::cout << "[Test Calibration] Round " << round_index << " calibration:" << std::endl;
        std::cout << "  timer_adjustment_y=" << calib->timer_calibration_adjustment_y << std::endl;
        std::cout << "  sa_adjustment_y=" << calib->sa_calibration_adjustment_y << std::endl;
        std::cout << "  timer_base_y=" << calib->timer_base_y << std::endl;
        std::cout << "  sa_base_y=" << calib->sa_base_y << std::endl;
        std::cout << "  char_p1=" << calib->detected_char_p1 << std::endl;
        std::cout << "  char_p2=" << calib->detected_char_p2 << std::endl;
        std::cout << "  ctrl_p1=" << calib->detected_control_type_p1 << std::endl;
        std::cout << "  ctrl_p2=" << calib->detected_control_type_p2 << std::endl;
    }
}

static void on_round_end_cb(int round_index, const RoundResult *result, void *ctx)
{
    std::cout << "[Test Calibration] Round " << round_index << " ended" << std::endl;
}

static void on_match_end_cb(const MatchResult *result, void *ctx)
{
    std::cout << "[Test Calibration] Match ended" << std::endl;
}

static void on_error_cb(const char *msg, void *ctx)
{
    std::cerr << "[Test Calibration] Error: " << msg << std::endl;
}

int main(int argc, char *argv[])
{
    if (argc < 3)
    {
        std::cerr << "Usage: test_calibration <template_pack_path> <video_path>" << std::endl;
        return 1;
    }

    const char *template_pack_path = argv[1];
    const char *video_path = argv[2];

    if (!template_pack_path || template_pack_path[0] == '\0')
    {
        std::cerr << "Error: template_pack_path must not be empty" << std::endl;
        return 1;
    }

    if (!video_path || video_path[0] == '\0')
    {
        std::cerr << "Error: video_path must not be empty" << std::endl;
        return 1;
    }

    std::cout << "[Test Calibration] Template pack path: " << template_pack_path << std::endl;
    std::cout << "[Test Calibration] Creating scanner for: " << video_path << std::endl;

    ScanConfig config = {};
    config.template_pack_path = template_pack_path;
    config.on_calib_failure = CALIB_ASK;
    config.frame_stride = 1;
    config.hud_redetect_interval = 60;
    config.max_frames = 1; // Limit frames for calibration test
    config.debug_save_roi = 1; // Enable debug ROI saving

    ScannerHandle handle = scanner_open(video_path, &config);
    if (!handle)
    {
        std::cerr << "[Test Calibration] Failed to open scanner: " << scanner_get_last_error() << std::endl;
        return 1;
    }

    std::cout << "[Test Calibration] Scanner opened successfully" << std::endl;

    int total_frames = scanner_get_total_frames(handle);
    std::cout << "[Test Calibration] Total frames: " << total_frames << std::endl;

    ScanHandlers handlers = {};
    handlers.ctx = nullptr;
    handlers.on_frame = on_frame_cb;
    handlers.on_round_start = on_round_start_cb;
    handlers.on_round_end = on_round_end_cb;
    handlers.on_match_end = on_match_end_cb;
    handlers.on_error = on_error_cb;

    int ret = scanner_scan(handle, &handlers);
    if (ret != 0)
    {
        std::cerr << "[Test Calibration] scanner_scan failed: " << scanner_get_last_error() << std::endl;
        scanner_close(handle);
        return 1;
    }

    std::cout << "[Test Calibration] Scan completed. Frames processed: " << g_frame_count << std::endl;
    std::cout << "[Test Calibration] Round start seen: " << (g_round_start_seen ? "yes" : "no") << std::endl;
    std::cout << "[Test Calibration] Calibration seen: " << (g_calibration_seen ? "yes" : "no") << std::endl;

    if (!g_round_start_seen)
    {
        std::cerr << "[Test Calibration] FAIL: No round start detected" << std::endl;
        scanner_close(handle);
        return 1;
    }

    if (!g_calibration_seen)
    {
        std::cerr << "[Test Calibration] FAIL: Calibration not completed" << std::endl;
        scanner_close(handle);
        return 1;
    }

    scanner_close(handle);
    std::cout << "[Test Calibration] Done - PASS" << std::endl;
    return 0;
}
