#include "scanner_api.h"
#include <iostream>
#include <string>
#include <vector>
#include <map>

struct RoundTransition
{
    int frame_index;
    int round_index;
    const char* state_name;
};

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cerr << "Usage: test_round_detection <video_path>" << std::endl;
        return 1;
    }

    const char* video_path = argv[1];

    std::cout << "[Test] Creating scanner for: " << video_path << std::endl;

    ScanConfig config = {};
    config.template_pack_path = "..\\..\\..\\src-tauri\\templates";
    config.on_calib_failure = CALIB_ASK;
    config.frame_stride = 1;
    config.hud_redetect_interval = 60;
    config.max_frames = 0;

    ScannerHandle handle = scanner_create(video_path, &config);
    if (!handle)
    {
        std::cerr << "[Test] Failed to create scanner: " << scanner_get_last_error() << std::endl;
        return 1;
    }

    std::cout << "[Test] Scanner created successfully" << std::endl;

    MatchMetadata metadata;
    if (scanner_get_metadata(handle, &metadata) != 1)
    {
        std::cerr << "[Test] Failed to get metadata: " << scanner_get_last_error() << std::endl;
        scanner_destroy(handle);
        return 1;
    }

    std::cout << "[Test] Metadata:" << std::endl;
    std::cout << "  Resolution: " << metadata.source_resolution << std::endl;
    std::cout << "  FPS: " << metadata.source_fps << std::endl;
    std::cout << "  Total frames: " << metadata.total_frames << std::endl;
    std::cout << "  Character P1: " << metadata.character_name_p1 << std::endl;
    std::cout << "  Character P2: " << metadata.character_name_p2 << std::endl;

    // Read all frames and track round transitions
    FrameTelemetry telemetry;
    InputEvent input_event;
    MoveEvent move_event;
    int frame_count = 0;
    int prev_round_index = -1;
    bool match_ended_detected = false;
    std::vector<RoundTransition> transitions;

    std::cout << "[Test] Reading all frames..." << std::endl;

    while (true)
    {
        int ret = scanner_next_all(handle, &telemetry, &input_event, &move_event);
        if (ret == 0)
        {
            std::cout << "[Test] End of stream at frame " << frame_count << std::endl;
            break;
        }
        else if (ret < 0)
        {
            std::cerr << "[Test] Error reading frame: " << scanner_get_last_error() << std::endl;
            scanner_destroy(handle);
            return 1;
        }

        // Detect round index changes
        if (telemetry.round_index != prev_round_index)
        {
            RoundTransition t;
            t.frame_index = telemetry.frame_index;
            t.round_index = telemetry.round_index;
            t.state_name = "unknown";
            transitions.push_back(t);
            prev_round_index = telemetry.round_index;

            std::cout << "[Test] Round change at frame " << telemetry.frame_index
                      << " -> round_index=" << telemetry.round_index
                      << " hp_reset=" << telemetry.hp_reset << std::endl;
        }

        // Print progress every 100 frames
        if (frame_count % 100 == 0)
        {
            std::cout << "[Test] Frame " << frame_count
                      << " round=" << telemetry.round_index
                      << " hp_p1=" << telemetry.hp_p1
                      << " hp_p2=" << telemetry.hp_p2
                      << " drive_p1=" << telemetry.drive_p1
                      << " drive_p2=" << telemetry.drive_p2 << std::endl;
        }

        frame_count++;

        // Safety limit to prevent infinite loop
        if (frame_count > 100000)
        {
            std::cerr << "[Test] Safety limit reached" << std::endl;
            break;
        }
    }

    std::cout << "\n=== Test Results ===" << std::endl;
    std::cout << "Total frames read: " << frame_count << std::endl;
    std::cout << "Round transitions: " << transitions.size() << std::endl;

    for (size_t i = 0; i < transitions.size(); i++)
    {
        std::cout << "  Transition " << i << ": frame=" << transitions[i].frame_index
                  << " round_index=" << transitions[i].round_index << std::endl;
    }

    // Verify we detected at least round 1 starting
    bool round1_detected = false;
    for (const auto& t : transitions)
    {
        if (t.round_index == 1)
        {
            round1_detected = true;
            break;
        }
    }

    if (!round1_detected)
    {
        std::cerr << "[Test] WARNING: Round 1 was not detected!" << std::endl;
    }
    else
    {
        std::cout << "[Test] PASS: Round 1 detected" << std::endl;
    }

    scanner_destroy(handle);
    std::cout << "[Test] Done" << std::endl;
    return 0;
}
