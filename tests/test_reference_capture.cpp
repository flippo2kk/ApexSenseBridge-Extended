#ifdef NDEBUG
#undef NDEBUG
#endif
#include "cli/ReferenceCapture.h"
#include "cli/LiveReferenceCapture.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <iomanip>
#include <sstream>
#include <thread>
#include <chrono>
#endif

using asb::cli::ReferenceClip;
using asb::dualsense::DualSenseFeedback;
using asb::dualsense::FeedbackKind;

namespace {
std::vector<char> read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    assert(in);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::string readText(const std::filesystem::path& path) {
    const auto data = read(path);
    return {data.begin(), data.end()};
}
}

#ifdef _WIN32
static void testLiveIpc() {
    using namespace asb::cli;
    const auto pid = GetCurrentProcessId();
    std::ostringstream token;
    token << std::hex << std::setfill('0') << std::setw(16) << pid
          << std::setw(16) << referenceNow100ns();
    LiveReferenceCapture live(token.str(), pid);
    live.start();
    const auto name = "Local\\ApexSenseBridge.Session." + token.str() + ".Reference";
    HANDLE mapping = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
    assert(mapping);
    auto* block = static_cast<ReferenceIpcBlock*>(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE,
                                                              0, 0, sizeof(ReferenceIpcBlock)));
    assert(block && block->magic == kReferenceIpcMagic && block->ownerPid == pid);
    auto put = [](std::uint32_t& field, std::uint32_t value) {
        std::atomic_ref<std::uint32_t>(field).store(value, std::memory_order_release);
    };
    auto get = [](std::uint32_t& field) {
        return std::atomic_ref<std::uint32_t>(field).load(std::memory_order_acquire);
    };
    auto awaitAck = [&](std::uint32_t id) {
        for (int i = 0; i < 100; ++i) {
            const auto stable = get(block->statusSequence);
            if (!(stable & 1u) && get(block->ackSequence) == id &&
                get(block->statusSequence) == stable) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return false;
    };
    // Invalid sender must never create a recorder, even when the remaining
    // request fields look valid. No actual process/audio is captured.
    put(block->requestSequence, 1);
    put(block->command, 1); put(block->senderPid, pid + 1);
    put(block->gamePid, 123); put(block->seconds, 1); put(block->creationLow, 1);
    put(block->requestSequence, 2);
    assert(awaitAck(2));
    assert(get(block->result) == 1 && get(block->phase) == 0);
    // A valid Stop while idle is acknowledged as cancellation, still without recording.
    put(block->requestSequence, 3);
    put(block->command, 2); put(block->senderPid, pid);
    put(block->gamePid, 0); put(block->seconds, 0); put(block->creationLow, 0);
    put(block->requestSequence, 4);
    assert(awaitAck(4));
    assert(get(block->result) == 0 &&
           get(block->phase) == static_cast<std::uint32_t>(ReferencePhase::Cancelled));
    live.stop();
    UnmapViewOfFile(block);
    CloseHandle(mapping);
}
#endif

int main() {
#ifdef _WIN32
    testLiveIpc();
#endif
    asb::cli::ReferenceIpcBlock request{};
    request.requestSequence = 2;
    request.senderPid = 100;
    request.command = static_cast<std::uint32_t>(asb::cli::ReferenceCommand::Start);
    request.gamePid = 123;
    request.seconds = 30;
    request.creationLow = 17;
    assert(asb::cli::validReferenceRequest(request, 100));
    assert(!asb::cli::validReferenceRequest(request, 101));
    request.seconds = 61;
    assert(!asb::cli::validReferenceRequest(request, 100));
    request.seconds = 1;
    request.requestSequence = 3;
    assert(!asb::cli::validReferenceRequest(request, 100));
    request.requestSequence = 4;
    request.command = static_cast<std::uint32_t>(asb::cli::ReferenceCommand::Stop);
    assert(!asb::cli::validReferenceRequest(request, 100));
    request.gamePid = request.seconds = request.creationLow = 0;
    assert(asb::cli::validReferenceRequest(request, 100));

    constexpr std::int64_t origin = 1000000000;
    ReferenceClip clip(1);
    const auto directory = std::filesystem::temp_directory_path() /
        ("asb-reference-test-" + std::to_string(asb::cli::referenceNow100ns()));
    const auto created = std::filesystem::create_directory(directory);
    assert(created);

    std::array<float, 960> audio;
    audio.fill(0.5f);
    clip.audio(audio.data(), 480, {origin, true, false}, origin + 100000); // ignored before arm
    clip.arm(origin);
    clip.audio(audio.data(), 480, {origin, true, false}, origin + 100000); // 10 ms
    clip.audio(audio.data(), 480, {origin + 100000, true, false}, origin + 200000);
    clip.audio(audio.data(), 480, {origin + 100000, true, false}, origin + 200000); // overlap
    clip.audio(audio.data(), 480, {0, false, true}, origin + 400000); // estimated 30 ms

    DualSenseFeedback native{};
    native.kind = FeedbackKind::AudioHapticWaveform2k;
    native.audioSequence = 1;
    native.leftHapticSamples2k.fill(1234);
    native.rightHapticSamples2k.fill(-5678);
    clip.native(native, origin + 80000);
    native.audioSequence = 3; // one missing 8ms packet
    clip.native(native, origin + 240000);
    clip.native(native, origin + 240000); // duplicate
    native.audioSequence = 4;
    native.translatedGameAudio = true;
    clip.native(native, origin + 320000);
    native.translatedGameAudio = false;
    native.kind = FeedbackKind::AudioHapticWaveform;
    native.audioSequence = 1;
    clip.native(native, origin + 400000);
    clip.disarm();
    clip.native(native, origin + 480000); // ignored
    clip.write(directory, origin + 500000, 123, "synthetic_test");

    const auto manifest = readText(directory / "manifest.json");
    assert(manifest.find("\"has_paired_coverage\": true") != std::string::npos);
    assert(manifest.find("\"missing_sequence_blocks\":1") != std::string::npos);
    assert(manifest.find("\"duplicate_blocks\":1") != std::string::npos);
    assert(manifest.find("\"sample_rate\":1000") != std::string::npos);
    assert(manifest.find("\"sample_rate\":2000") != std::string::npos);

    const auto game = read(directory / "game.mask");
    assert(game.size() == 2400);
    assert(std::count(game.begin(), game.end(), char{1}) == 1440);
    const auto haptic = read(directory / "dualsense-2000.mask");
    assert(haptic.size() == 100);
    assert(std::count(haptic.begin(), haptic.end(), char{1}) == 32);
    assert(std::all_of(haptic.begin(), haptic.begin() + 16, [](char c){ return c == 1; }));
    assert(std::all_of(haptic.begin() + 16, haptic.begin() + 32, [](char c){ return c == 0; }));
    assert(std::all_of(haptic.begin() + 32, haptic.begin() + 48, [](char c){ return c == 1; }));

    const auto wav = read(directory / "dualsense-2000.wav");
    assert(wav.size() == 44 + 100 * 4);
    const auto u16 = [&wav](std::size_t offset){
        return static_cast<std::uint16_t>(static_cast<unsigned char>(wav[offset]) |
            (static_cast<unsigned char>(wav[offset + 1]) << 8));
    };
    assert(u16(44) == 1234);
    assert(static_cast<std::int16_t>(u16(46)) == -5678);
    assert(u16(44 + 16 * 4) == 0);
    const auto packets = readText(directory / "packets.csv");
    assert(packets.find("game,48000,300000,400000,1440,480,0,3,480,0") != std::string::npos);
    assert(packets.find("dualsense-2000,2000,160000,240000,32,16,3,5,16,0") != std::string::npos);

    // Delete only the precise test files produced in our uniquely created directory.
    for (const char* name : {"game.wav", "game.mask", "dualsense-1000.wav", "dualsense-1000.mask",
                             "dualsense-2000.wav", "dualsense-2000.mask", "packets.csv", "manifest.json"})
        std::filesystem::remove(directory / name);
    std::filesystem::remove(directory);
}
