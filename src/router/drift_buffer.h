// Hovercraft Audio - input from one clock, read on another (Windows sound).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// With Windows sound the microphone and the speakers can be two devices (a USB
// microphone and the laptop's speakers), each with its own crystal: one runs a
// little faster than the other. A plain queue between them empties or fills up
// slowly, and every few minutes a whole period was silent (it ran dry) or a
// piece was skipped (it overflowed): a click (found 2026-12-12).
//
// This queue keeps about three periods in it (room for a packet that comes in
// just after a period is read, while the clocks have drifted) and follows the drift by
// reading a very little faster or slower (at most 0.3 %, smoothly, with cubic
// interpolation), so nothing is ever left out or doubled. Only when the input
// stops (the device went away) or comes in a burst far beyond any drift does it
// fill with silence or let go of the oldest, and say so.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ar {

// The frames the queue keeps: read once this many came in, and held at it from
// then on (two periods, room for a whole packet, and the frames the
// interpolation needs). packet: 0, or less than a period: a period.
inline uint32_t DriftTarget(uint32_t period, uint32_t packet) { return 2 * period + std::max(packet, period) + 3; }

class DriftBuffer {
public:
    // packet: how many frames come in at once, when that is more than a period
    // (an app's sound from Windows comes in 10 ms packets, the router may run at
    // 128 frames): the target leaves room for a whole packet.
    void Reset(uint32_t channels, uint32_t period, uint32_t packet = 0) {
        ch_ = channels;
        period_ = period;
        packet_ = std::max(packet, period);
        buf_.clear();
        buf_.reserve(static_cast<size_t>(period) * channels * 8);
        pos_ = 1.0;
        ratio_ = 1.0;
        primed_ = false;
    }

    // Frames that came in (interleaved, ch_ values a frame); data null: silence.
    void Push(const float* data, uint32_t frames) {
        const size_t old = buf_.size();
        buf_.resize(old + static_cast<size_t>(frames) * ch_);
        if (data) std::memcpy(buf_.data() + old, data, static_cast<size_t>(frames) * ch_ * sizeof(float));
        else std::fill(buf_.begin() + static_cast<ptrdiff_t>(old), buf_.end(), 0.0f);
        // Far more than any drift (a burst after a stall): keep the newest, at the target.
        const double most = Target() + packet_ + 2.0 * period_ + 1;
        if (Frames() - pos_ > most) {
            const size_t keep = static_cast<size_t>(Target()) + 2;
            const size_t drop = Frames() - keep;
            buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(drop * ch_));
            pos_ = 1.0;
            ++dropped_;
        }
    }

    // One period into out[c][0..period). False: not enough came in (it was
    // silent; it waits for the target again before it plays on).
    bool Pull(float* const* out) {
        if (!primed_) {
            if (Frames() - pos_ < Target()) return Silence(out, false);
            primed_ = true;
        }
        // Reading speed: a little faster when more than the target is queued, a
        // little slower when less. Changed smoothly: no audible pitch change.
        const double error = (Frames() - pos_ - Target()) / period_;
        const double want = 1.0 + std::clamp(0.003 * error, -0.003, 0.003);
        ratio_ += 0.02 * (want - ratio_);
        // Enough for the whole period, with the frames the interpolation needs?
        if (pos_ + ratio_ * period_ + 3.0 > static_cast<double>(Frames())) {
            primed_ = false;
            return Silence(out, true);
        }
        for (uint32_t i = 0; i < period_; ++i) {
            const size_t i0 = static_cast<size_t>(pos_);
            const float t = static_cast<float>(pos_ - static_cast<double>(i0));
            const float* a = &buf_[(i0 - 1) * ch_];
            const float* b = &buf_[i0 * ch_];
            const float* c = &buf_[(i0 + 1) * ch_];
            const float* d = &buf_[(i0 + 2) * ch_];
            for (uint32_t k = 0; k < ch_; ++k) {
                // Catmull-Rom: smooth, and exact at t = 0 (no change when the clocks agree).
                const float p0 = a[k], p1 = b[k], p2 = c[k], p3 = d[k];
                out[k][i] = p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
            }
            pos_ += ratio_;
        }
        // Let go of what was read, keeping one frame before the read position.
        const size_t used = static_cast<size_t>(pos_) - 1;
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(used * ch_));
        pos_ -= static_cast<double>(used);
        return true;
    }

    double Ratio() const { return ratio_; }
    double Queued() const { return Frames() - pos_; }
    uint64_t Starved() const { return starved_; }  // periods it had to fill with silence after it played
    uint64_t Dropped() const { return dropped_; }  // bursts it let go of

private:
    double Frames() const { return ch_ ? static_cast<double>(buf_.size() / ch_) : 0.0; }
    double Target() const { return DriftTarget(period_, packet_); }
    bool Silence(float* const* out, bool count) {
        for (uint32_t k = 0; k < ch_; ++k) std::memset(out[k], 0, period_ * sizeof(float));
        if (count) ++starved_;
        return false;
    }

    std::vector<float> buf_;  // interleaved frames
    uint32_t ch_ = 0, period_ = 0, packet_ = 0;
    double pos_ = 1.0;        // the read position, in frames (one frame of history before it)
    double ratio_ = 1.0;      // frames read for each frame written
    bool primed_ = false;
    uint64_t starved_ = 0, dropped_ = 0;
};

// ---------------------------------------------------------------------------
// What Windows sound adds to the latency an app is told, in frames on top of
// the one buffer the driver counts itself (Device::InLatency / OutLatency).
// Apps were told Windows' own figure alone (GetStreamLatency: 0 on every device
// looked at), so a microphone recorded in Live on Windows sound landed 15 to 40
// ms late against the track (audit of 1.2.0, DEV-1).

// The input, which goes through the queue above. When a period is read, its
// first frame is DriftTarget frames behind the newest one queued (one period
// of that is the buffer the driver counts), and the newest one queued is half
// a packet old on average, as packets come in whole.
// 1203 frames (25 ms) at a period and packet of 480; 851 (18 ms) at 128 / 480.
// streamLatency: Windows' own figure for the microphone, in frames.
inline uint32_t DriftInLatency(uint32_t period, uint32_t packet, uint32_t streamLatency = 0) {
    return DriftTarget(period, packet) - period + (packet ? packet : period) / 2 + streamLatency;
}

// The output, shared mode: a period written is not the next one Windows plays.
// One period is queued before the start and stays ahead of every period
// written since (Windows takes one period at each pass of its engine), so
// that much comes on top of Windows' own figure. (Exclusive mode: Windows'
// figure is that one buffer already: left as it is.)
inline uint32_t SharedOutLatency(uint32_t period, uint32_t streamLatency) { return period + streamLatency; }

// Whether an input that came in has stopped coming (Windows sound's
// microphone, read on the speakers' tick). A USB microphone unplugged while the
// speakers played on was never opened again, and no one heard why: the
// speakers kept the cycle going, so nothing failed (1.0.0 bug round,
// 2026-12-13). Packets come at least every 10 ms while it runs; none for half a
// second after some came means it stopped. (One that never gave any is left
// alone: some take a while to start.)
class InputWatch {
public:
    static constexpr uint64_t kStallMs = 500;

    void Start(uint64_t nowMs) {
        last_ = nowMs;
        got_ = false;
    }
    // After one look at the input at nowMs, `packets` of them read. True: it stopped.
    bool Stopped(uint32_t packets, uint64_t nowMs) {
        if (packets) {
            last_ = nowMs;
            got_ = true;
            return false;
        }
        return got_ && nowMs - last_ > kStallMs;
    }

private:
    uint64_t last_ = 0;
    bool got_ = false;
};

}  // namespace ar
