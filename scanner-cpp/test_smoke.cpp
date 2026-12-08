#include "scanner_api.h"
#include <iostream>
#include <string>

/**
 * test_smoke.cpp - Smoke test for the st6_scanner library.
 *
 * Purpose: Verifies the scanner can open a video file, stream frames via the
 * callback-based API, and report basic telemetry (HP, Drive, SA gauges) for
 * both players. Limited to 200 frames to keep the test quick.
 *
 * Usage (from scanner-cpp/ directory):
 *   .\build\Release\test_smoke.exe <template_pack_path> <video_path>
 */
// Global state for callbacks (avoid lambda capture issues with C function pointers)
static int g_frame_count = 0;
static int g_round1_start_frame = 0;
static int g_round_start_frame = 0;

static void on_frame_cb(const FrameTelemetryNew* tel, const InputEventNew* inp, const MoveEventNew* mov, void* ctx) {
    g_frame_count++;
    if (g_frame_count % 60 == 0) {
        int elapsed_frames = tel->frame_number - g_round_start_frame;
        int elapsed_seconds = elapsed_frames / 60;
        int remaining_time = 99 - elapsed_seconds;
        if (remaining_time < 0) remaining_time = 0;

        std::printf("[Test] %4dF (%3ds): P1(HP=%.2f, SA=%d(%.2f), DG=%.1f, BO=%d), P2(HP=%.2f, SA=%d(%.2f), DG=%.1f, BO=%d)\n",
                    tel->frame_number, remaining_time,
                    tel->hp_p1, tel->sa_p1, tel->sa_bar_p1, tel->drive_p1, tel->burnout_p1,
                    tel->hp_p2, tel->sa_p2, tel->sa_bar_p2, tel->drive_p2, tel->burnout_p2);
    }
}

static void on_round_start_cb(int round_index, const CalibrationResult* calib, void* ctx) {
    if (round_index == 1) {
        if (calib && calib->calibration_done) {
            g_round_start_frame = calib->round_start_frame;
        }
    } else {
        std::cout << "[Test] Round " << round_index <<  " started at frame " << g_round_start_frame << std::endl;
    }
}

static void on_round_end_cb(int round_index, const RoundResult* result, void* ctx) {
    std::cout << "[Test Smoke] Round " << round_index << " ended: winner=P" << result->winner
              << " reason=" << result->end_reason << std::endl;
}

static void on_match_end_cb(const MatchResult* result, void* ctx) {
    std::cout << "[Test Smoke] Match ended: winner=P" << result->match_winner
              << " (" << result->p1_wins << "-" << result->p2_wins << ")" << std::endl;
}

static void on_error_cb(const char* msg, void* ctx) {
    std::cerr << "[Test Smoke] Error: " << msg << std::endl;
}

int main(int argc, char* argv[])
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
    config.max_frames = 0;

    ScannerHandle handle = scanner_open(video_path, &config);
    if (!handle)
    {
        std::cerr << "[Test Smoke] Failed to open scanner: " << scanner_get_last_error() << std::endl;
        return 1;
    }

    std::cout << "[Test Smoke] Scanner opened successfully" << std::endl;

    int total_frames = scanner_get_total_frames(handle);
    std::cout << "[Test Smoke] Total frames: " << total_frames << std::endl;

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
        std::cerr << "[Test Smoke] scanner_scan failed: " << scanner_get_last_error() << std::endl;
        scanner_close(handle);
        return 1;
    }

    std::cout << "[Test Smoke] Scan completed. Frames processed: " << g_frame_count << std::endl;

    scanner_close(handle);
    std::cout << "[Test Smoke] Done - PASS" << std::endl;
    return 0;
}
