#include "scanner_api.h"
#include <iostream>
#include <string>
#include <cstdio>

/**
 * test_in_battle_gauge.cpp - Gauge validation test for the st6_scanner library.
 *
 * Purpose: Validates gauge values (HP, Drive, SA) during Round 1 only.
 * Outputs gauge state every 180 frames (3 seconds @ 60fps) in a human-readable
 * format. Stops scanning when Round 1 ends.
 *
 * Usage (from scanner-cpp/ directory):
 *   .\build\Release\test_in_battle_gauge.exe <template_pack_path> <video_path>
 */

// Global state for callbacks (avoid lambda capture issues with C function pointers)
static int g_frame_count = 0;
static int g_output_frame_count = 0;
static bool g_round1_started = false;
static bool g_round1_ended = false;
static bool g_hp_valid = true;
static bool g_drive_valid = true;
static bool g_sa_valid = true;
static ScannerHandle g_scanner_handle = nullptr;
static int g_round1_start_frame = 0;  // Frame number when round 1 starts

static void on_frame_cb(const FrameTelemetryNew* tel, const InputEventNew* inp, const MoveEventNew* mov, void* ctx)
{
    // Only process Round 1 frames
    if (!g_round1_started || g_round1_ended)
        return;

    g_frame_count++;

    // Validate ranges
    if (tel->hp_p1 < 0.0 || tel->hp_p1 > 1.0) g_hp_valid = false;
    if (tel->hp_p2 < 0.0 || tel->hp_p2 > 1.0) g_hp_valid = false;
    if (tel->drive_p1 < 0.0 || tel->drive_p1 > 6.0) g_drive_valid = false;
    if (tel->drive_p2 < 0.0 || tel->drive_p2 > 6.0) g_drive_valid = false;
    if (tel->sa_p1 < 0 || tel->sa_p1 > 3) g_sa_valid = false;
    if (tel->sa_p2 < 0 || tel->sa_p2 > 3) g_sa_valid = false;
    if (tel->drive_low_p1 < 0 || tel->drive_low_p1 > 1) g_drive_valid = false;
    if (tel->drive_low_p2 < 0 || tel->drive_low_p2 > 1) g_drive_valid = false;

    // Output every 60 frames (1 second @ 60fps) for per-frame verification
    if (g_frame_count % 60 == 0) {
        int elapsed_frames = tel->frame_number - g_round1_start_frame;
        int elapsed_seconds = elapsed_frames / 60;
        int remaining_time = 99 - elapsed_seconds;
        if (remaining_time < 0) remaining_time = 0;

        std::printf("[Test] %4dF (%3ds): P1(HP=%.2f, SA=%d, DG=%.1f, BO=%d), P2(HP=%.2f, SA=%d, DG=%.1f, BO=%d)\n",
                    tel->frame_number, remaining_time,
                    tel->hp_p1, tel->sa_p1, tel->drive_p1, tel->burnout_p1,
                    tel->hp_p2, tel->sa_p2, tel->drive_p2, tel->burnout_p2);
        g_output_frame_count++;
    }
}

static void on_round_start_cb(int round_index, const CalibrationResult* calib, void* ctx)
{
    if (round_index == 1) {
        g_round1_started = true;
        if (calib) {
            g_round1_start_frame = calib->round_start_frame;
        }
        std::cout << "[Test InBattleGauge] Round 1 started at frame " << g_round1_start_frame << std::endl;
    }
}

static void on_round_end_cb(int round_index, const RoundResult* result, void* ctx)
{
    if (round_index == 1 && g_round1_started) {
        g_round1_ended = true;
        std::cout << "[Test InBattleGauge] Round 1 ended: winner=P" << result->winner << std::endl;
    }
}

static void on_match_end_cb(const MatchResult* result, void* ctx)
{
    std::cout << "[Test InBattleGauge] Match ended" << std::endl;
}

static void on_error_cb(const char* msg, void* ctx)
{
    std::cerr << "[Test InBattleGauge] Error: " << msg << std::endl;
}

int main(int argc, char* argv[])
{
    if (argc < 3)
    {
        std::cerr << "Usage: test_in_battle_gauge <template_pack_path> <video_path>" << std::endl;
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

    std::cout << "[Test InBattleGauge] Template pack path: " << template_pack_path << std::endl;
    std::cout << "[Test InBattleGauge] Creating scanner for: " << video_path << std::endl;

    ScanConfig config = {};
    config.template_pack_path = template_pack_path;
    config.on_calib_failure = CALIB_ASK;
    config.frame_stride = 1;
    config.hud_redetect_interval = 60;
    config.max_frames = 1200; // Stop 600 frames (10 sec @ 60fps) after round start
    config.debug_save_roi = 0; // Enable gauge ROI image saving for debugging

    ScannerHandle handle = scanner_open(video_path, &config);
    if (!handle)
    {
        std::cerr << "[Test InBattleGauge] Failed to open scanner: " << scanner_get_last_error() << std::endl;
        return 1;
    }

    g_scanner_handle = handle;

    std::cout << "[Test InBattleGauge] Scanner opened successfully" << std::endl;

    int total_frames = scanner_get_total_frames(handle);
    std::cout << "[Test InBattleGauge] Total frames: " << total_frames << std::endl;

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
        std::cerr << "[Test InBattleGauge] scanner_scan failed: " << scanner_get_last_error() << std::endl;
        scanner_close(handle);
        return 1;
    }

    std::cout << "[Test InBattleGauge] Scan completed. Frames processed: " << g_frame_count << std::endl;
    std::cout << "[Test InBattleGauge] Output lines: " << g_output_frame_count << std::endl;

    if (!g_round1_started)
    {
        std::cerr << "[Test InBattleGauge] FAIL: Round 1 not detected" << std::endl;
        scanner_close(handle);
        return 1;
    }

    if (!g_round1_ended)
    {
        std::cerr << "[Test InBattleGauge] FAIL: Round 1 did not end within scanned frames" << std::endl;
        scanner_close(handle);
        return 1;
    }

    std::cout << "[Test InBattleGauge] === SUMMARY ===" << std::endl;
    std::cout << "[Test InBattleGauge] Phase 1 (HP):     " << (g_hp_valid ? "PASS" : "FAIL") << " (range 0.0-1.0)" << std::endl;
    std::cout << "[Test InBattleGauge] Phase 2 (Drive):  " << (g_drive_valid ? "PASS" : "FAIL") << " (range 0.0-6.0)" << std::endl;
    std::cout << "[Test InBattleGauge] Phase 3 (SA):     " << (g_sa_valid ? "PASS" : "FAIL") << " (range 0-3)" << std::endl;

    if (!g_hp_valid || !g_drive_valid || !g_sa_valid)
    {
        std::cerr << "[Test InBattleGauge] FAIL: Invalid gauge values detected" << std::endl;
        scanner_close(handle);
        return 1;
    }

    scanner_close(handle);
    std::cout << "[Test InBattleGauge] Done - PASS" << std::endl;
    return 0;
}
