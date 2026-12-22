// Hovercraft Audio - unit tests for the driver fixes of the 1.0.0 bug round (2026-12-13),
// read into unit_tests.cpp's main(). Each part names the bug it guards against.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
{
    // D12: NearestBuffer never loops for ever: a smallest size of 0 or less (the
    // doubling never grew) and a huge largest (it overflowed).
    {
        const long big = std::numeric_limits<long>::max();
        CHECK(ar::NearestBuffer(100, 0, 2048, -1) == 128);
        CHECK(ar::NearestBuffer(100, -5, 2048, -1) == 128);
        CHECK(ar::NearestBuffer(300, 32, big, -1) == 256);
        CHECK(ar::NearestBuffer(5000, 0, big, -1) == 4096);
        CHECK(ar::NearestBuffer(big - 1, 1, big, -1) == (1L << 30));  // the largest power of two below it
        CHECK(ar::NearestBuffer(0, 0, 0, -1) == 1);
        CHECK(ar::NearestBuffer(-7, -5, -9, -1) == 1);
        CHECK(ar::NearestBuffer(100, 0, 2048, 0) == 1);
        CHECK(ar::NearestBuffer(big - 1, 1, big, 1L << 30) == big);  // steps of 2^30: no overflow either
        // As before for sizes drivers really report.
        CHECK(ar::NearestBuffer(100, 64, 2048, 8) == 104);
        CHECK(ar::NearestBuffer(300, 32, 2048, -1) == 256);
        CHECK(ar::NearestBuffer(256, 256, 256, 0) == 256);
    }

    // D9: a holder entry (and a slot) let go of carries no start time any more,
    // so the next app that claims it is never taken for a reused pid.
    {
        ar::DirectHolder h{};
        const uint32_t me = GetCurrentProcessId();
        const uint64_t started = ar::ProcessStartTime(me);
        ar::WriteHolderApp(h, L"Old app", started + 10000000);  // another process's start time
        CHECK(ar::HolderPidReused(h, me));
        ar::ClearAppStamp(h.app);
        uint64_t t = 0;
        CHECK(!ar::HolderStarted(h, t));
        CHECK(!ar::HolderPidReused(h, me));
        CHECK(h.app[0] == 0);
        for (int i = 0; i < 5; ++i) CHECK(h.app[ar::kStampAt + i] == 0);
        // A new stamp after it reads as before.
        ar::WriteHolderApp(h, L"New app", started);
        CHECK(ar::HolderStarted(h, t) && t == started && !ar::HolderPidReused(h, me));
    }

    // D2: a look that found only the stand-in (the interface not plugged in) is
    // kept a shorter time than one at the chosen device.
    {
        CHECK(!ar::LookFresh(0, 100, false));
        CHECK(ar::LookFresh(1000, 1000 + ar::kLookKeepMs - 1, false));
        CHECK(!ar::LookFresh(1000, 1000 + ar::kLookKeepMs, false));
        CHECK(ar::LookFresh(1000, 1000 + ar::kStandInLookKeepMs - 1, true));
        CHECK(!ar::LookFresh(1000, 1000 + ar::kStandInLookKeepMs, true));
        CHECK(!ar::LookFresh(1000, 3000, true) && ar::LookFresh(1000, 3000, false));
        CHECK(ar::kStandInLookKeepMs < ar::kLookKeepMs);
        CHECK(!ar::LookFresh(1000, 999, false));  // the clock behind it
    }

    // D6: a refusing createBuffers asks the app to restart once for each format,
    // not every time the app comes back with the same buffer size.
    {
        ar::RestartAsk ask;
        CHECK(ask.Should(false, 0, 128, 48000));
        CHECK(!ask.Should(false, 0, 128, 48000));
        CHECK(!ask.Should(false, 0, 128, 48000));
        CHECK(ask.Should(true, 5, 128, 48000));   // another way to play
        CHECK(!ask.Should(true, 5, 128, 48000));
        CHECK(ask.Should(true, 6, 128, 48000));   // the router's generation changed
        CHECK(ask.Should(true, 6, 256, 48000));   // another buffer
        CHECK(ask.Should(true, 6, 256, 44100));   // another rate
        CHECK(!ask.Should(true, 6, 256, 44100));
        ask.Clear();                              // the app made its buffers
        CHECK(ask.Should(true, 6, 256, 44100));
    }

    // E5: the sample-rate refusal names a place that exists: on Windows sound
    // Hovercraft Audio's Settings or Windows' Sound settings, on an interface its
    // own settings window. Both fit getErrorMessage's 124 characters.
    {
        const std::string asio = ar::RateRefusalText(true), win = ar::RateRefusalText(false);
        CHECK(asio.find("settings window") != std::string::npos);
        CHECK(win.find("Windows' Sound settings") != std::string::npos);
        CHECK(win.find("Hovercraft Audio's Settings") != std::string::npos);
        CHECK(win.find("settings window") == std::string::npos);
        CHECK(asio.size() < 124 && win.size() < 124);
    }

    // D3: a "go" answered with silence: the half of that cycle zeroed for the
    // channels the app uses (only up to the buffer), the cycle marked done.
    {
        std::unique_ptr<ar::ClientSlot> s(new ar::ClientSlot());
        for (int h = 0; h < 2; ++h)
            for (int ch = 0; ch < ar::kClientChannels; ++ch)
                for (int i = 0; i < ar::kMaxFrames; ++i) s->out[h][ch][i] = 1.0f;
        s->activeOut.store((1u << 0) | (1u << 5));
        s->goCycle.store(7);
        ar::AnswerWithSilence(*s, 7, 128);
        CHECK(s->doneCycle.load() == 7);
        CHECK(s->out[1][0][0] == 0.0f && s->out[1][0][127] == 0.0f && s->out[1][5][127] == 0.0f);
        CHECK(s->out[1][5][128] == 1.0f);  // past the buffer: untouched
        CHECK(s->out[1][1][0] == 1.0f);    // a channel the app does not use: untouched
        CHECK(s->out[0][0][0] == 1.0f);    // the other half: untouched
        ar::AnswerWithSilence(*s, 8, 100000);  // a buffer past the largest: held to it
        CHECK(s->doneCycle.load() == 8 && s->out[0][5][ar::kMaxFrames - 1] == 0.0f);
    }

    // D7: an ASIO interface on a thread of ours that asks to be opened again: what
    // it asked goes to the watcher, and the wait goes on passing messages (Idle
    // is called again and waits) instead of only sleeping from then on.
    {
        drvfix::FakeDevice d;
        ar::DeviceAsks asks;
        ar::IdleAndPassOn(d, asks, 0);
        CHECK(d.idles == 1 && !asks.reopen.load() && d.clears == 0);  // nothing asked
        d.reopen = true;
        d.notes = ar::Device::kNoteLatency;
        ar::IdleAndPassOn(d, asks, 0);
        CHECK(asks.reopen.load() && !asks.settingsChanged.load());
        CHECK(asks.notes.load() == ar::Device::kNoteLatency);
        CHECK(!d.reopen && d.clears == 1);  // cleared on the device
        ar::IdleAndPassOn(d, asks, 0);
        CHECK(d.idles == 3 && d.clears == 1);  // the next wait passes messages again
        d.reopen = d.settings = true;
        ar::IdleAndPassOn(d, asks, 0);
        CHECK(asks.settingsChanged.load());
    }

    // Windows' default device changed: Windows sound opened again at the app's
    // rate and buffer is swapped in, started; any other (or none) leaves the old
    // one, and the app is asked to restart instead.
    {
        int stops = 0;
        auto make = [&](uint32_t rate, uint32_t frames, bool startOk) {
            return [&stops, rate, frames, startOk]() -> std::unique_ptr<ar::Device> {
                auto n = std::make_unique<drvfix::FakeDevice>();
                n->rate = rate;
                n->frames = frames;
                n->startOk = startOk;
                n->stops = &stops;
                n->outs = 6;
                return n;
            };
        };
        auto old = std::make_unique<drvfix::FakeDevice>();
        old->stops = &stops;
        std::unique_ptr<ar::Device> dev = std::move(old);
        const ar::Device* first = dev.get();
        CHECK(!ar::ReopenAtFormat(dev, 48000, 128, make(44100, 128, true)));  // another rate
        CHECK(dev.get() == first && stops == 1);
        CHECK(!ar::ReopenAtFormat(dev, 48000, 128, make(48000, 480, true)));  // another buffer
        CHECK(dev.get() == first);
        CHECK(!ar::ReopenAtFormat(dev, 48000, 128, make(48000, 128, false)));  // would not start
        CHECK(dev.get() == first);
        CHECK(!ar::ReopenAtFormat(dev, 48000, 128, [] { return std::unique_ptr<ar::Device>(); }));  // none there
        CHECK(dev.get() == first);
        CHECK(ar::ReopenAtFormat(dev, 48000, 128, make(48000, 128, true)));
        CHECK(dev.get() != first && dev->OutChannels() == 6);
        CHECK(static_cast<drvfix::FakeDevice*>(dev.get())->started);
    }
    // SynthMaster (GitHub issue #1, 2026-12-22): "Unsupported ASIO channel type!"
    // with 32-bit float. Apps that take whole numbers only get those; every other
    // app floats as before.
    {
        CHECK(ar::WantsIntegerSamples("SynthMaster3"));
        CHECK(ar::WantsIntegerSamples("synthmaster3free"));
        CHECK(ar::WantsIntegerSamples("SynthMasterOne"));
        CHECK(!ar::WantsIntegerSamples("Ableton Live 12 Suite"));
        CHECK(!ar::WantsIntegerSamples("FL64"));
        CHECK(!ar::WantsIntegerSamples("ar_test_host"));
        CHECK(!ar::WantsIntegerSamples("MySynthMaster"));  // the start of the name only
        // Full scale, the ends, silence, and not a number.
        CHECK(ar::ToInt32(0.0f) == 0);
        CHECK(ar::ToInt32(0.5f) == (1 << 30));
        CHECK(ar::ToInt32(-1.0f) == INT32_MIN);
        CHECK(ar::ToInt32(1.0f) == INT32_MAX);
        CHECK(ar::ToInt32(3.0f) == INT32_MAX && ar::ToInt32(-3.0f) == INT32_MIN);
        CHECK(ar::ToInt32(std::numeric_limits<float>::quiet_NaN()) == 0);
        CHECK(ar::FromInt32(INT32_MIN) == -1.0f && ar::FromInt32(1 << 30) == 0.5f && ar::FromInt32(0) == 0.0f);
        // There and back: a float's own precision kept (the counting signal of the
        // tests too: steps of 1/65536).
        float f[6] = {0.0f, 1.0f / 65536.0f, 0.25f, -0.7f, 0.999f, 12345.0f / 65536.0f};
        int32_t i[6];
        float back[6];
        ar::FloatsToInt32(f, i, 6);
        ar::Int32ToFloats(i, back, 6);
        for (int k = 0; k < 6; ++k) CHECK(back[k] == f[k]);
        // SynthMaster's I/O Setup sorts the names and keeps the choice by place:
        // its channels' names sort in their own order; everyone else's as before.
        CHECK(ar::ChannelName(false, 0, true) == "Out 01" && ar::ChannelName(true, 15, true) == "In 16");
        CHECK(ar::ChannelName(false, 0, false) == "Out 1" && ar::ChannelName(false, 31, false) == "Out 32");
        std::vector<std::string> names;
        for (long c = 0; c < ar::kIntegerAppChannels; ++c) names.push_back(ar::ChannelName(false, c, true));
        CHECK(std::is_sorted(names.begin(), names.end()));
    }
}
