// Headers the driver fix tests need (1.0.0 bug round, 2026-12-13). Included at the top of unit_tests.cpp.
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../common/sample_format.h"
#include "../driver/driver_logic.h"
#include "../router/asio_util.h"
#include "../router/drift_buffer.h"

namespace drvfix {

// A sound device that does only what a test tells it (driver_logic.h's pieces
// take any ar::Device).
struct FakeDevice : ar::Device {
    uint32_t rate = 48000, frames = 128, ins = 2, outs = 2;
    bool reopen = false, settings = false, startOk = true, started = false;
    uint32_t notes = 0;
    int idles = 0, clears = 0;
    int* stops = nullptr;  // counts Stop calls, outliving the device

    bool Open(const ar::DeviceConfig&, std::string&) override { return true; }
    bool Start(std::string&) override {
        started = startOk;
        return startOk;
    }
    void Stop() override {
        started = false;
        if (stops) ++*stops;
    }
    bool WaitPeriod(uint32_t) override { return false; }
    void ReadInput(float* const*) override {}
    bool WriteOutput(const float* const*) override { return true; }
    uint32_t Rate() const override { return rate; }
    uint32_t Frames() const override { return frames; }
    uint32_t InChannels() const override { return ins; }
    uint32_t OutChannels() const override { return outs; }
    uint32_t InLatency() const override { return 0; }
    uint32_t OutLatency() const override { return 0; }
    std::wstring Name() const override { return L"fake"; }
    std::string Describe() const override { return "fake"; }
    bool NeedsReopen() const override { return reopen; }
    bool SettingsChanged() const override { return settings; }
    void ClearReopen() override {
        reopen = settings = false;
        ++clears;
    }
    uint32_t TakeNotes() override {
        const uint32_t n = notes;
        notes = 0;
        return n;
    }
    // As an ASIO interface: false at once while it asks to be opened again.
    bool Idle(uint32_t) override {
        ++idles;
        return !reopen;
    }
};

}  // namespace drvfix
