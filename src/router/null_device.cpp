// Hovercraft Audio - a silent device with an exact clock, for tests.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// Ticks every period from a high-resolution timer, aimed at absolute times so
// the clock never drifts. With loopback on, what goes out comes back in one
// period later, which lets a test measure a whole round trip.
#include <windows.h>

#include <cstring>
#include <vector>

#include "device.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace ar {
namespace {

class NullDevice final : public Device {
public:
    ~NullDevice() override {
        if (timer_) CloseHandle(timer_);
        if (owner_) CloseHandle(owner_);
    }

    bool Open(const DeviceConfig& cfg, std::string& error) override {
        rate_ = cfg.rate ? cfg.rate : 48000;
        frames_ = cfg.frames ? cfg.frames : 128;
        if (frames_ > 4096) frames_ = 4096;
        loopback_ = cfg.loopback;
        if (cfg.exclusive) {
            // One program at a time, like a single-client ASIO driver: the tests
            // check that a second app goes elsewhere and that the router waits.
            owner_ = CreateMutexW(nullptr, TRUE, L"Local\\AudioRouterTestClockOwner");
            if (!owner_ || GetLastError() == ERROR_ALREADY_EXISTS) {
                if (owner_) CloseHandle(owner_);
                owner_ = nullptr;
                error = "the test clock is in use by another program";
                return false;
            }
            exclusive_ = true;
        }
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS);
        if (!timer_) {
            error = "no high-resolution timer";
            return false;
        }
        for (auto& ch : back_) ch.assign(frames_, 0.0f);
        return true;
    }

    bool Start(std::string&) override {
        LARGE_INTEGER f, now;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&now);
        freq_ = f.QuadPart;
        start_ = now.QuadPart;
        tick_ = 0;
        return true;
    }

    void Stop() override {}

    bool WaitPeriod(uint32_t) override {
        ++tick_;
        const int64_t target =
            start_ + static_cast<int64_t>((static_cast<double>(tick_) * frames_ / rate_) * freq_);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const int64_t left = target - now.QuadPart;
        if (left > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(static_cast<double>(left) * 1e7 / freq_);
            if (due.QuadPart < 0 && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(timer_, INFINITE);
            }
        }
        return true;
    }

    void ReadInput(float* const* in) override {
        for (uint32_t c = 0; c < kChannels; ++c) {
            if (loopback_) {
                std::memcpy(in[c], back_[c].data(), frames_ * sizeof(float));
            } else {
                std::memset(in[c], 0, frames_ * sizeof(float));
            }
        }
    }

    bool WriteOutput(const float* const* out) override {
        if (loopback_) {
            for (uint32_t c = 0; c < kChannels; ++c) {
                std::memcpy(back_[c].data(), out[c], frames_ * sizeof(float));
            }
        }
        return true;
    }

    uint32_t Rate() const override { return rate_; }
    uint32_t Frames() const override { return frames_; }
    uint32_t InChannels() const override { return kChannels; }
    uint32_t OutChannels() const override { return kChannels; }
    uint32_t InLatency() const override { return 0; }
    uint32_t OutLatency() const override { return 0; }
    std::wstring Name() const override { return loopback_ ? L"Test clock (loopback)" : L"Test clock"; }
    std::string Describe() const override {
        return "null device " + std::to_string(rate_) + " Hz, " + std::to_string(frames_) +
               " frames" + (loopback_ ? ", loopback" : "") + (exclusive_ ? ", one program at a time" : "");
    }

private:
    static constexpr uint32_t kChannels = 8;
    HANDLE timer_ = nullptr;
    HANDLE owner_ = nullptr;  // exclusive: held while open (released when the device is closed or the program ends)
    bool exclusive_ = false;
    uint32_t rate_ = 48000, frames_ = 128;
    bool loopback_ = false;
    int64_t freq_ = 1, start_ = 0;
    uint64_t tick_ = 0;
    std::vector<float> back_[kChannels];
};

}  // namespace

std::unique_ptr<Device> MakeNullDevice() { return std::make_unique<NullDevice>(); }

}  // namespace ar
