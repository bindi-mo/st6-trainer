#include "scanner_api.h"
#include <iostream>
#include <string>

/**
 * test_in_battle.cpp - In-battle telemetry test for the st6_scanner library.
 *
 * Purpose: Verifies the scanner produces valid gauge values during active
 * battle frames. Validates HP (0.0-1.0), Drive (0.0-6.0), and SA (0-3)
 * ranges for both players across up to 500 frames.
 *
 * Usage (from scanner-cpp/ directory):
 *   .\build\Release\test_in_battle.exe <template_pack_path> <video_path>
 */
// Global state for callbacks (avoid lambda capture issues with C function pointers)
static int g_battle_frame_count = 0;
static bool g_in_battle_seen = false;
static bool g_hp_valid = true;
static bool g_drive_valid = true;
static bool g_sa_valid = true;

static void on_frame_cb(const FrameTelemetryNew* tel, const InputEventNew* inp, const MoveEventNew* mov, void* ctx) {
    g_in_battle_seen = true;
    g_battle_frame_count++;

    // Validate ranges
    if (tel->hp_p1 < 0.0 || tel->hp_p1 > 1.0) g_hp_valid = false;
    if (tel->hp_p2 < 0.0 || tel->hp_p2 > 1.0) g_hp_valid = false;
    if (tel->drive_p1 < 0.0 || tel->drive_p1 > 6.0) g_drive_valid = false;
    if (tel->drive_p2 < 0.0 || tel->drive_p2 > 6.0) g_drive_valid = false;
    if (tel->sa_p1 < 0 || tel->sa_p1 > 3) g_sa_valid = false;
    if (tel->sa_p2 < 0 || tel->sa_p2 > 3) g_sa_valid = false;

    if (g_battle_frame_count <= 5 || g_battle_frame_count % 100 == 0) {
        std::cout << "[Test InBattle] Frame " << tel->frame_number
                  << " round=" << tel->round_index
                  << " hp_p1=" << tel->hp_p1 << " hp_p2=" << tel->hp_p2
                  << " drive_p1=" << tel->drive_p1 << " drive_p2=" << tel->drive_p2
                  << " sa_p1=" << tel->sa_p1 << " sa_p2=" << tel->sa_p2
                  << " burnout_p1=" << tel->burnout_p1 << " burnout_p2=" << tel->burnout_p2 << std::endl;
    }
}

static void on_round_start_cb(int round_index, const CalibrationResult* calib, void* ctx) {
    std::cout << "[Test InBattle] Round " << round_index << " started" << std::endl;
}

static void on_round_end_cb(int round_index, const RoundResult* result, void* ctx) {
    std::cout << "[Test InBattle] Round " << round_index << " ended: winner=P" << result->winner << std::endl;
}

static void on_match_end_cb(const MatchResult* result, void* ctx) {
    std::cout << "[Test InBattle] Match ended" << std::endl;
}

static void on_error_cb(const char* msg, void* ctx) {
    std::cerr << "[Test InBattle] Error: " << msg << std::endl;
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
    config.max_frames = 500; // Limit frames for in-battle test

    ScannerHandle handle = scanner_open(video_path, &config);
    if (!handle)
    {
        std::cerr << "[Test InBattle] Failed to open scanner: " << scanner_get_last_error() << std::endl;
        return 1;
    }

    std::cout << "[Test InBattle] Scanner opened successfully" << std::endl;

    int total_frames = scanner_get_total_frames(handle);
    std::cout << "[Test InBattle] Total frames: " << total_frames << std::endl;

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
        std::cerr << "[Test InBattle] scanner_scan failed: " << scanner_get_last_error() << std::endl;
        scanner_close(handle);
        return 1;
    }

    std::cout << "[Test InBattle] Scan completed. Battle frames: " << g_battle_frame_count << std::endl;
    std::cout << "[Test InBattle] In battle seen: " << (g_in_battle_seen ? "yes" : "no") << std::endl;
    std::cout << "[Test InBattle] HP valid: " << (g_hp_valid ? "yes" : "no") << std::endl;
    std::cout << "[Test InBattle] Drive valid: " << (g_drive_valid ? "yes" : "no") << std::endl;
    std::cout << "[Test InBattle] SA valid: " << (g_sa_valid ? "yes" : "no") << std::endl;

    if (!g_in_battle_seen)
    {
        std::cerr << "[Test InBattle] FAIL: No battle frames detected" << std::endl;
        scanner_close(handle);
        return 1;
    }

    if (!g_hp_valid || !g_drive_valid || !g_sa_valid)
    {
        std::cerr << "[Test InBattle] FAIL: Invalid gauge values" << std::endl;
        scanner_close(handle);
        return 1;
    }

    scanner_close(handle);
    std::cout << "[Test InBattle] Done - PASS" << std::endl;
    return 0;
}
