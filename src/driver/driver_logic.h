// Hovercraft Audio - small pieces of the driver (driver.cpp), kept apart so tests reach them.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>

#include "../common/protocol.h"
#include "../router/device.h"

namespace ar {

// ---------------------------------------------------------------------------
// The look kept for a moment (driver.cpp g_look): what the last real look at
// the device found, so an app that opens and closes the driver many times in a
// row is answered without opening the device each time.
constexpr ULONGLONG kLookKeepMs = 5000;
// A look that found only the stand-in (the chosen interface taken, or not
// plugged in) is kept a shorter time: an app opened again right after the
// interface came back was told Windows sound's rate and buffer for 5 s more
// (1.0.0 bug round, 2026-12-13).
constexpr ULONGLONG kStandInLookKeepMs = 1500;

inline bool LookFresh(ULONGLONG at, ULONGLONG now, bool standIn) {
    if (!at || now < at) return false;
    return now - at < (standIn ? kStandInLookKeepMs : kLookKeepMs);
}

// ---------------------------------------------------------------------------
// A createBuffers that has to refuse (the app asks for another buffer than the
// way it plays now runs at) asks the app to restart: once for each format the
// app should come back with. A host that keeps its buffer size across a
// restart (it only disposes and makes its buffers again) was asked again and
// again, every 300 ms, for ever (1.0.0 bug round, 2026-12-13).
struct RestartAsk {
    bool any = false;
    bool routed = false;
    uint32_t gen = 0, frames = 0, rate = 0;
    // True the first time for this way, router generation, buffer and rate:
    // ask. False: asked for exactly this already.
    bool Should(bool r, uint32_t g, uint32_t f, uint32_t rt) {
        if (any && r == routed && g == gen && f == frames && rt == rate) return false;
        any = true;
        routed = r;
        gen = g;
        frames = f;
        rate = rt;
        return true;
    }
    // The app made its buffers: a later refusal asks again.
    void Clear() { any = false; }
};

// ---------------------------------------------------------------------------
// A restart request sent a moment later from a thread of ours (driver.cpp
// RestartSoon) called the app's callbacks 300 ms after the driver's own call
// had returned, with nothing that tied it to the driver or to those callbacks:
// an app that had let go of its buffers, or of the driver, by then was called
// through a pointer it may have freed (audit of 1.2.0, DRV-3). The driver
// keeps one gate for the callbacks such requests go through and closes it
// when they end; the thread calls only through a gate still open.
class CallGate {
public:
    // A thread of ours about to call the app: true if it still may (then
    // Leave after the call). Counted BEFORE the gate is looked at, and Close
    // looks the other way round: one of the two always sees the other.
    bool Enter() {
        calls_.fetch_add(1, std::memory_order_seq_cst);
        if (open_.load(std::memory_order_seq_cst)) {
            Mine() = this;
            return true;
        }
        calls_.fetch_sub(1);
        return false;
    }
    void Leave() {
        Mine() = nullptr;
        calls_.fetch_sub(1);
    }
    // No call through it from now on. A call under way on another thread is
    // waited for, up to waitMs (never for ever: the app's own thread may be the
    // one that call waits for); one on this very thread (the app closes the
    // driver from inside our call) is not. False: one was still under way.
    bool Close(uint32_t waitMs = 2000) {
        open_.store(false, std::memory_order_seq_cst);
        const int mine = Mine() == this ? 1 : 0;
        for (uint32_t i = 0; calls_.load(std::memory_order_seq_cst) > mine; ++i) {
            if (i >= waitMs) return false;
            Sleep(1);
        }
        return true;
    }

private:
    // The gate this thread is inside a call of (null: none).
    static const CallGate*& Mine() {
        thread_local const CallGate* g = nullptr;
        return g;
    }
    std::atomic<bool> open_{true};
    std::atomic<int> calls_{0};
};

// ---------------------------------------------------------------------------
// An app on the router whose generation changed (the router opened its device
// again): its buffers still fit when the router runs at their rate and size
// (again). They are its own slot's, so it plays on with them, no restart
// (audit of 1.2.0, DRV-1: the router went to another buffer and came back, and
// an app that does not restart when asked stayed silent for good).
inline bool FitsBuffers(uint32_t routerRate, uint32_t routerFrames, uint32_t buffersRate, uint32_t buffersFrames) {
    if (routerFrames > static_cast<uint32_t>(kMaxFrames)) routerFrames = kMaxFrames;
    return buffersRate != 0 && buffersFrames != 0 && routerRate == buffersRate && routerFrames == buffersFrames;
}

// ---------------------------------------------------------------------------
// The text an app gets when it asks for another sample rate (an app never
// changes it: it is one rate for every app). On an interface both places that
// set it are named: Hovercraft Audio's Settings tab (the interface is then set
// to the rate chosen there) and the interface's own settings window (the text
// named only that one: audit of 1.2.0, DEV-11). On Windows sound there is no
// device settings window to name (1.0.0 bug round, 2026-12-13).
inline const char* RateRefusalText(bool asio) {
    return asio ? "The sample rate is the same for every app: change it in Hovercraft Audio's Settings or the interface's settings window."
                : "The sample rate is Windows' setting: change it in Hovercraft Audio's Settings or Windows' Sound settings.";
}

// ---------------------------------------------------------------------------
// A slot's outputs of one half (cycle & 1) made silent, for the channels the
// app uses.
inline void SilenceOut(ClientSlot& s, uint64_t cycle, uint32_t frames) {
    if (frames > static_cast<uint32_t>(kMaxFrames)) frames = kMaxFrames;
    const uint32_t mask = s.activeOut.load();
    for (uint32_t ch = 0; ch < static_cast<uint32_t>(kClientChannels); ++ch)
        if (mask & (1u << ch)) std::memset(s.out[cycle & 1][ch], 0, frames * sizeof(float));
}

// The router's "go" for this cycle answered with silence (its Done event is
// set by the caller): the router waits for every slot it read as running, up
// to its deadline, and counts one that does not answer as late.
inline void AnswerWithSilence(ClientSlot& s, uint64_t cycle, uint32_t frames) {
    SilenceOut(s, cycle, frames);
    s.doneCycle.store(cycle, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// A device opened off the app's thread (DirectEngine's own thread) passes what
// it asked for on to the driver's watcher through these: a new rate or buffer
// in its own settings, a resync, new latencies.
struct DeviceAsks {
    std::atomic<bool> reopen{false};
    std::atomic<bool> settingsChanged{false};
    std::atomic<uint32_t> notes{0};      // Device::kNote... bits
    std::atomic<uint32_t> switched{0};   // Windows sound opened again on the new default device (count)
};

// One wait of an ASIO interface that runs on a thread of ours (it calls the
// cycle on its own audio thread), passing its window's messages. Once the
// interface asked to be opened again (its reset, new latencies, a resync),
// Idle returned at once every time, the window got no more messages and
// nothing opened it again: what it asked is passed on to the watcher (as for
// an interface on the app's thread) and cleared here, so the messages go on
// (1.0.0 bug round, 2026-12-13).
inline void IdleAndPassOn(Device& dev, DeviceAsks& asks, uint32_t ms) {
    if (dev.Idle(ms)) return;
    if (dev.SettingsChanged()) asks.settingsChanged.store(true);
    asks.notes.fetch_or(dev.TakeNotes());
    asks.reopen.store(true);
    dev.ClearReopen();
}

// Windows sound asked to be opened again (Windows' default device changed, or
// the device went): a new one is opened with the same settings (no device id:
// Windows' default now) and swapped in, started, when it runs at the app's rate
// and buffer, so the app plays on without a restart. Otherwise the old one stays
// as it is and false comes back (the app must restart for another format).
// make: a new device, opened (null: none could be opened).
inline bool ReopenAtFormat(std::unique_ptr<Device>& dev, uint32_t rate, uint32_t frames,
                           const std::function<std::unique_ptr<Device>()>& make) {
    if (dev) dev->Stop();
    std::unique_ptr<Device> d = make();
    if (!d || d->Rate() != rate || d->Frames() != frames) return false;
    std::string err;
    if (!d->Start(err)) return false;
    dev = std::move(d);  // the old one closes here
    return true;
}

}  // namespace ar
