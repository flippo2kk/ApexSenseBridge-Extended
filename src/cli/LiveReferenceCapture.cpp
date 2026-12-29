#include "cli/LiveReferenceCapture.h"
#include "platform/SessionControl.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace asb::cli {
bool validReferenceRequest(const ReferenceIpcBlock& r, std::uint32_t ownerPid) noexcept {
    if (!ownerPid || r.senderPid != ownerPid || !r.requestSequence || (r.requestSequence & 1u))
        return false;
    if (r.command == static_cast<std::uint32_t>(ReferenceCommand::Stop))
        return !r.gamePid && !r.seconds && !r.creationLow && !r.creationHigh;
    if (r.command != static_cast<std::uint32_t>(ReferenceCommand::Start)) return false;
    return r.gamePid && r.gamePid != ownerPid && r.seconds >= 1 && r.seconds <= 60 &&
           (r.creationLow || r.creationHigh);
}

#ifdef _WIN32
namespace {
std::uint32_t load(std::uint32_t& v, std::memory_order order = std::memory_order_relaxed) noexcept {
    return std::atomic_ref<std::uint32_t>(v).load(order);
}
void store(std::uint32_t& v, std::uint32_t value,
           std::memory_order order = std::memory_order_relaxed) noexcept {
    std::atomic_ref<std::uint32_t>(v).store(value, order);
}
bool terminal(ReferencePhase p) {
    return p == ReferencePhase::Complete || p == ReferencePhase::Failed || p == ReferencePhase::Cancelled;
}
std::filesystem::path referenceRoot() {
    wchar_t path[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, path)))
        throw std::runtime_error("local recording directory unavailable");
    std::filesystem::path folder(path);
    return folder / "ApexSenseBridge" / "Recordings" / "DualSenseReference";
}
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value) CloseHandle(value); }
};
}
struct LiveReferenceCapture::Impl {
    const std::string token;
    const std::uint32_t ownerPid;
    Handle owner, mapping;
    ReferenceIpcBlock* block = nullptr;
    std::atomic_bool stopping{false}, hasRecorder{false};
    std::mutex recorderMutex;
    std::unique_ptr<ReferenceCapture> recorder;
    std::thread worker;
    std::uint32_t ack = 0, captureId = 0, result = 0;
    ReferenceStatus last{};

    Impl(std::string_view t, std::uint32_t pid) : token(t), ownerPid(pid) {
        if (!platform::isValidSessionToken(token) || !ownerPid)
            throw std::runtime_error("reference capture requires an owned bridge session");
        owner.value = OpenProcess(SYNCHRONIZE, FALSE, ownerPid);
        if (!owner.value) throw std::runtime_error("reference capture owner unavailable");
        const auto name = "Local\\ApexSenseBridge.Session." + token + ".Reference";
        const std::wstring wide(name.begin(), name.end());
        mapping.value = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            sizeof(ReferenceIpcBlock), wide.c_str());
        if (!mapping.value || GetLastError() == ERROR_ALREADY_EXISTS)
            throw std::runtime_error("reference capture IPC unavailable");
        block = static_cast<ReferenceIpcBlock*>(MapViewOfFile(
            mapping.value, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(ReferenceIpcBlock)));
        if (!block) throw std::runtime_error("reference capture IPC view unavailable");
        *block = ReferenceIpcBlock{};
        block->ownerPid = ownerPid;
    }
    ~Impl() {
        stop();
        if (block) UnmapViewOfFile(block);
    }
    void publish() noexcept {
        const auto odd = load(block->statusSequence) | 1u;
        store(block->statusSequence, odd, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        store(block->ackSequence, ack);
        store(block->captureId, captureId);
        store(block->phase, static_cast<std::uint32_t>(last.phase));
        store(block->elapsedMs, last.elapsedMs);
        store(block->result, result);
        store(block->statusSequence, odd + 1u, std::memory_order_release);
    }
    void poll() {
        const auto before = load(block->requestSequence, std::memory_order_acquire);
        if (!before || before == ack || (before & 1u)) return;
        ReferenceIpcBlock request{};
        request.requestSequence = before;
        request.command = load(block->command);
        request.senderPid = load(block->senderPid);
        request.gamePid = load(block->gamePid);
        request.seconds = load(block->seconds);
        request.creationLow = load(block->creationLow);
        request.creationHigh = load(block->creationHigh);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (load(block->requestSequence) != before) return;
        ack = before;
        result = 0;
        if (!validReferenceRequest(request, ownerPid)) {
            result = 1; // malformed or unauthorized
        } else if (request.command == static_cast<std::uint32_t>(ReferenceCommand::Stop)) {
            if (recorder) recorder->requestStop();
            else if (last.phase == ReferencePhase::Idle) last.phase = ReferencePhase::Cancelled;
        } else if (recorder) {
            result = 2; // already recording or saving
        } else {
            captureId = before;
            try {
                const auto root = referenceRoot();
                std::filesystem::create_directories(root);
                auto next = std::make_unique<ReferenceCapture>(
                    root / (token + "-" + std::to_string(captureId)),
                    request.gamePid, request.seconds,
                    (static_cast<std::uint64_t>(request.creationHigh) << 32U) | request.creationLow);
                next->start();
                {
                    std::lock_guard lock(recorderMutex);
                    recorder = std::move(next);
                    hasRecorder.store(true, std::memory_order_release);
                }
                last = recorder->status();
            } catch (const std::exception& e) {
                last = {ReferencePhase::Failed, 0};
                result = 3;
                std::cerr << "Reference capture IPC start failed: " << e.what() << '\n';
            }
        }
        publish();
    }
    void retire() noexcept {
        // Remove the fast-path pointer before joining the recording worker.
        std::unique_ptr<ReferenceCapture> old;
        {
            std::lock_guard lock(recorderMutex);
            hasRecorder.store(false, std::memory_order_release);
            old = std::move(recorder);
        }
        if (old) { old->stop(); last = old->status(); }
    }
    void run() noexcept {
        while (!stopping.load(std::memory_order_acquire) &&
               WaitForSingleObject(owner.value, 0) == WAIT_TIMEOUT) {
            try {
                if (recorder) {
                    const auto status = recorder->status();
                    if (status.phase != last.phase || status.elapsedMs / 100 != last.elapsedMs / 100) {
                        last = status;
                        publish();
                    }
                    if (terminal(last.phase)) { retire(); publish(); }
                }
                poll();
            } catch (...) {
                result = 3;
                retire();
                last.phase = ReferencePhase::Failed;
                publish();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        retire();
        publish();
    }
    void start() { worker = std::thread([this] { run(); }); }
    void requestStop() noexcept { stopping.store(true, std::memory_order_release); }
    void stop() noexcept { requestStop(); if (worker.joinable()) worker.join(); }
    void native(const dualsense::DualSenseFeedback& feedback) noexcept {
        if (stopping.load(std::memory_order_relaxed) || !hasRecorder.load(std::memory_order_acquire))
            return;
        std::unique_lock lock(recorderMutex, std::try_to_lock);
        if (lock && recorder) recorder->native(feedback);
    }
};
#else
struct LiveReferenceCapture::Impl {
    Impl(std::string_view, std::uint32_t) { throw std::runtime_error("reference capture IPC requires Windows"); }
    void start() {}
    void requestStop() noexcept {}
    void stop() noexcept {}
    void native(const dualsense::DualSenseFeedback&) noexcept {}
};
#endif
LiveReferenceCapture::LiveReferenceCapture(std::string_view token, std::uint32_t ownerPid)
    : impl_(std::make_unique<Impl>(token, ownerPid)) {}
LiveReferenceCapture::~LiveReferenceCapture() = default;
void LiveReferenceCapture::start() { impl_->start(); }
void LiveReferenceCapture::requestStop() noexcept { impl_->requestStop(); }
void LiveReferenceCapture::stop() noexcept { impl_->stop(); }
void LiveReferenceCapture::native(const dualsense::DualSenseFeedback& feedback) noexcept { impl_->native(feedback); }
} // namespace asb::cli
