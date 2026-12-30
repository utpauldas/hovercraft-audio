// Hovercraft Audio - the real sound device under the router, and its clock.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ar {

struct DeviceConfig {
    uint32_t rate = 48000;      // null device (and WASAPI exclusive); an ASIO device keeps its own rate
    uint32_t frames = 128;      // wanted period; the device may round it
    bool capture = false;       // open the device's inputs too
    bool loopback = false;      // null device only: outputs come back as inputs
    bool exclusive = false;     // null device only: one program at a time, like a single-client ASIO driver
    // WASAPI: shared (the default: other programs keep playing on that device),
    // exclusive, or auto (exclusive, else shared). Exclusive only when asked for:
    // "auto" is what a buffer smaller than Windows shares stands for in the
    // window's Settings (kept in device.txt as exclusive=1; 1.2.2).
    std::string mode = "shared";
    std::wstring renderId;      // empty: Windows' default output
    std::wstring captureId;     // empty: Windows' default input
    std::wstring asioName;      // ASIO: the driver's name as listed under HKLM\SOFTWARE\ASIO
    // ASIO: the window handle the host gave (an app's own window, when the
    // driver opens the device inside that app); none: a hidden one of our own.
    HWND parent = nullptr;
    // ASIO: raise the interface driver's audio thread to "Pro Audio" priority
    // (the router does; inside someone else's app that thread is left as it is).
    bool boost = true;
    // ASIO runs at the interface's own buffer unless the window's Buffer asked
    // for another.
    bool forceFrames = false;
    // The sample rate chosen in the window's Settings (owner, 2026-12-13: the
    // user sets it there); 0: the device's own. Windows sound runs at it and
    // Windows converts to the device's own rate; an ASIO interface is set to it
    // (one that does not take it keeps its own, and RateNote says so).
    uint32_t chosenRate = 0;
};

// The rates the Settings page offers.
inline const uint32_t kCommonRates[] = {44100, 48000, 88200, 96000, 176400, 192000};

// All buffers are deinterleaved float, [channel][frame], frames = Frames().
class Device {
public:
    virtual ~Device() = default;
    virtual bool Open(const DeviceConfig& cfg, std::string& error) = 0;
    virtual bool Start(std::string& error) = 0;
    virtual void Stop() = 0;
    // Blocks until the device wants the next period. False: error or timeout.
    virtual bool WaitPeriod(uint32_t timeoutMs) = 0;
    virtual void ReadInput(float* const* in) = 0;
    virtual bool WriteOutput(const float* const* out) = 0;

    virtual uint32_t Rate() const = 0;
    virtual uint32_t Frames() const = 0;
    virtual uint32_t InChannels() const = 0;
    virtual uint32_t OutChannels() const = 0;
    virtual uint32_t InLatency() const = 0;   // frames on top of one buffer
    virtual uint32_t OutLatency() const = 0;
    virtual std::wstring Name() const = 0;
    virtual std::string Describe() const = 0; // format, period, for the log
    // The buffer sizes the device allows (0: any).
    virtual uint32_t MinFrames() const { return 0; }
    virtual uint32_t MaxFrames() const { return 0; }
    // Windows sound: the periods Windows' shared engine offers on this device
    // (0: not known), whichever way it is opened now. These are the buffers at
    // which other programs keep their sound: the window marks them with a tick,
    // and offers smaller ones with a warning (owner, 2026-12-28, after a review:
    // "the lowest buffer was 480").
    virtual uint32_t SharedMinFrames() const { return 0; }
    virtual uint32_t SharedMaxFrames() const { return 0; }
    // ...whether Hovercraft Audio has the device for itself alone now (Windows'
    // exclusive mode: smaller buffers, and other programs are silent on it), and
    // why Windows did not give it alone when that was asked (empty: it did, or
    // it was not asked): it plays shared then.
    // ...the smallest buffer the device runs at when held alone (0: not known).
    virtual uint32_t AloneMinFrames() const { return 0; }
    virtual bool Alone() const { return false; }
    virtual std::string AloneNote() const { return {}; }
    // The device asked to be opened again (an ASIO driver's rate or buffer
    // changed; Windows sound: its device went away, its microphone stopped, or
    // Windows' default device changed). Windows sound says so from WaitPeriod
    // or WriteOutput returning false.
    virtual bool NeedsReopen() const { return false; }
    // Why, in a few words for the log ("Windows' default output changed");
    // empty: not said (1.0.0 bug round, 2026-12-13).
    virtual std::string ReopenReason() const { return {}; }
    // ...because its own settings changed (rate or buffer in its panel), not a
    // resync or a new latency: then its settings count from now on.
    virtual bool SettingsChanged() const { return false; }
    // Forget a reopen request (it was handled another way, or came too soon).
    virtual void ClearReopen() {}
    // The device's own notes since the last call (kNote... bits), then cleared:
    // an app playing straight to it gets them passed on.
    static constexpr uint32_t kNoteResync = 1, kNoteLatency = 2;
    virtual uint32_t TakeNotes() { return 0; }
    // The device's own settings window (ASIO drivers have one). False: none.
    virtual bool OpenPanel() { return false; }
    // Periods lost, if the device counts them itself (an ASIO driver calls back
    // in bursts, so a late wake-up says nothing there; a period the router did
    // not fill in time does).
    virtual bool CountsGlitches() const { return false; }
    // Sample rates the device can be set to; empty: any it is asked for.
    virtual std::vector<uint32_t> Rates() const { return {}; }
    // The rates the Settings page may offer for this device (ASIO: those the
    // interface takes; Windows sound: any, Windows converts). Empty: none.
    virtual std::vector<uint32_t> SettableRates() const { return {}; }
    // Why the rate chosen in Settings is not the one playing ("'X' does not take
    // 44100 Hz"); empty: it is, or none was chosen.
    virtual std::string RateNote() const { return {}; }

    // A device that calls back on its own audio thread (ASIO) runs the router's
    // cycle there: SetCycle before Start, cleared after Stop; meanwhile the
    // clock thread calls Idle (false: stop, the device asked to reopen).
    using Cycle = std::function<void(float* const* in, float* const* out)>;
    virtual bool RunsCycles() const { return false; }
    virtual void SetCycle(Cycle) {}
    virtual bool Idle(uint32_t ms) {
        Sleep(ms);
        return true;
    }
    virtual uint64_t Glitches() const { return 0; }
};

// Windows sound on the default device (renderId / captureId empty) follows
// Windows' default: headphones or a Bluetooth set that become the default take
// over, as in every other program (1.0.0 bug round, 2026-12-13). This says
// whether a change of the default (render: the output; id: the new default,
// null: none) concerns what was opened: the bit to set (1 output, 2 input), or 0.
struct DefaultFollow {
    bool output = false, input = false;  // which ones follow the default
    std::wstring outId, inId;            // the devices opened then (empty: none)

    uint32_t Change(bool render, const wchar_t* id) const {
        if (render ? !output : !input) return 0;
        const std::wstring& had = render ? outId : inId;
        const bool same = id ? had == id : had.empty();
        return same ? 0u : (render ? 1u : 2u);
    }
};

// An ASIO interface's answer about one channel's sample format (its
// getChannelInfo), as Open takes it: why the interface cannot be opened, or
// empty. answered: the call worked; type: what it said; bytes: the size of one
// sample of that type (0: a format Hovercraft Audio does not know). A channel
// the interface did not answer for was taken as 32-bit float: buffers that are
// really whole numbers then play float bit patterns, full-scale noise (audit
// of 1.2.0, DEV-9). Never a guess now: it is not opened, and says why.
inline std::string ChannelFormatError(const std::string& driver, bool input, long channel, bool answered, long type,
                                      uint32_t bytes) {
    if (!answered)
        return "'" + driver + "' does not say the sample format of its " + (input ? "input " : "output ") +
               std::to_string(channel + 1);
    if (!bytes) return "'" + driver + "' uses a sample format Hovercraft Audio does not know (" + std::to_string(type) + ")";
    return {};
}

std::unique_ptr<Device> MakeNullDevice();
std::unique_ptr<Device> MakeWasapiDevice();
std::unique_ptr<Device> MakeAsioDevice();
// ASIO drivers installed on this PC, by the name under HKLM\SOFTWARE\ASIO
// (Hovercraft Audio's own drivers left out).
std::vector<std::wstring> ListAsioDrivers();
// Whether that ASIO driver can be opened now: loads it and calls only its init,
// then drops it (no buffers, no sound, the sample rate untouched). A cheap
// first look before a full Open, for coming back to an interface that was not
// ready or unplugged. Call from a single-threaded-apartment thread.
bool ProbeAsioDriver(const std::wstring& name, std::string& error);

// Turn an app's samples into ones a device can take (state.h SafeSample),
// in place.
void MakeSafe(float* x, uint32_t n);

}  // namespace ar
