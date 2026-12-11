// The Scope: proves that what the panel draws and reads out is the real signal.
// Included inside main().
std::printf ("== Scope accuracy\n");
{
    using namespace ve::scope;
    const double twoPi = juce::MathConstants<double>::twoPi;
    auto sine = [twoPi] (double seconds, double hz, float amp, double rate, double phase0 = 0.0)
    {
        std::vector<float> v ((size_t) (seconds * rate));
        for (size_t i = 0; i < v.size(); ++i) v[i] = amp * (float) std::sin (twoPi * hz * (double) i / rate + phase0);
        return v;
    };
    auto feed = [] (Tap& tap, const std::vector<float>& dry, const std::vector<float>& out)
    {
        for (size_t i = 0; i < dry.size(); ++i) tap.push (dry[i], out[i]);
    };
    auto feedSame = [&feed] (Tap& tap, const std::vector<float>& x) { feed (tap, x, x); };

    // ---- S1: the traces are the input delayed by the reported latency, and the real output ----
    for (int q = 0; q < 2; ++q)
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::quality, (float) q);
        const auto phr = phrases (3.0);
        const auto r = render512 (p, phr);
        const int latency = p.getLatencySamples();
        const int n = 48000;
        std::vector<float> dry ((size_t) n), out ((size_t) n);
        const bool copied = p.scopeTap.copyLatest (dry.data(), out.data(), n);
        float dryErr = 0.0f, outErr = 0.0f;
        const size_t base = phr.size() - (size_t) n;
        for (int i = 0; i < n; ++i)
        {
            const size_t at = base + (size_t) i;
            const float expectDry = at >= (size_t) latency ? phr[at - (size_t) latency] : 0.0f;
            dryErr = std::max (dryErr, std::abs (dry[(size_t) i] - expectDry));
            outErr = std::max (outErr, std::abs (out[(size_t) i] - 0.5f * (r.left[at] + r.right[at])));
        }
        check (copied && latency > 0 && dryErr < 1.0e-6f && outErr < 1.0e-6f,
               juce::String::formatted ("S1: %s quality, the dry trace is the input %d samples late (the reported latency, max error %.2g) and the output trace is the host's output (max error %.2g)",
                                        q == 0 ? "Tracking" : "Mix", latency, (double) dryErr, (double) outErr));
    }

    // ---- S2: bypassed, the two traces are the same signal, sample for sample ----
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::abMatch, 0.0f);
        setParam (p, pid::bypass, 1.0f);
        render512 (p, phrases (2.0));
        const int n = 24000;
        std::vector<float> dry ((size_t) n), out ((size_t) n);
        const bool copied = p.scopeTap.copyLatest (dry.data(), out.data(), n);
        float err = 0.0f, peak = 0.0f;
        for (int i = 0; i < n; ++i) { err = std::max (err, std::abs (dry[(size_t) i] - out[(size_t) i])); peak = std::max (peak, std::abs (dry[(size_t) i])); }
        check (copied && peak > 0.05f && err < 1.0e-6f,
               juce::String::formatted ("S2: bypassed, the output trace lies exactly on the dry trace (max difference %.2g)", (double) err));
    }

    // ---- S3: processed, the output is time-aligned with the dry trace ----
    // A click train through the full preset; the dry/output cross-correlation peak, located to
    // a fraction of a sample, is where the output's energy sits relative to the dry trace.
    {
        auto peakLag = [] (const std::vector<float>& dry, const std::vector<float>& out)
        {
            const int n = (int) dry.size();
            double corr[129] = {};
            int bestLag = 0; double best = -1.0;
            for (int lag = -64; lag <= 64; ++lag)
            {
                double c = 0.0;
                for (int i = 64; i < n - 64; ++i) c += (double) dry[(size_t) i] * out[(size_t) (i + lag)];
                corr[lag + 64] = c;
                if (std::abs (c) > best) { best = std::abs (c); bestLag = lag; }
            }
            double frac = bestLag;
            if (bestLag > -64 && bestLag < 64)
            {
                const double a = std::abs (corr[bestLag + 63]), b = std::abs (corr[bestLag + 64]), c = std::abs (corr[bestLag + 65]);
                const double d = a - 2.0 * b + c;
                if (d < 0.0) frac = bestLag + 0.5 * (a - c) / d;
            }
            return frac;
        };
        std::vector<float> clicks ((size_t) (sr * 2.0), 0.0f);
        for (size_t i = 2400; i < clicks.size(); i += 4801) clicks[i] = 0.5f;
        auto lagOf = [&] (bool bypassSpace, float& distance)
        {
            VocalEngineProcessor p;
            p.loadPreset (1);
            p.prepareToPlay (sr, 512);
            if (bypassSpace)
                for (int s = 0; s < ve::rack::slots; ++s)
                    if (p.slotType (s) == ve::rack::space) p.setSlotBypass (s, true);
            render512 (p, clicks);
            distance = at (p.liveView.load().settings, EP::Distance);
            const int n = 48000;
            std::vector<float> dry ((size_t) n), out ((size_t) n);
            p.scopeTap.copyLatest (dry.data(), out.data(), n);
            return peakLag (dry, out);
        };
        float d0 = 0.0f, d1 = 0.0f;
        const double aligned = lagOf (true, d0);
        check (std::abs (aligned) <= 0.25,
               juce::String::formatted ("S3: every slot but Space: the output sits %+.3f samples from the dry trace (0 = aligned)", aligned));

        // Space's Distance darkens the dry voice with a 2nd-order low-pass (cutoff 20 kHz *
        // 0.25^Distance). Its group delay is real and should show on the scope: the same clicks
        // through that low-pass alone, measured the same way, must show the same shift.
        const double lag = lagOf (false, d1);
        const double fc = 20000.0 * std::pow (0.25, (double) juce::jlimit (0.0f, 1.0f, d1));
        const float mix = juce::jlimit (0.0f, 1.0f, d1 / 0.05f);
        ve::Biquad lp;
        lp.lowpass (sr, fc);
        std::vector<float> ref (clicks.size());
        for (size_t i = 0; i < clicks.size(); ++i) ref[i] = clicks[i] + mix * (lp.process (clicks[i]) - clicks[i]);
        const std::vector<float> refDry (clicks.end() - 48000, clicks.end()), refOut (ref.end() - 48000, ref.end());
        const double expect = peakLag (refDry, refOut);
        check (lag > 0.1 && std::abs (lag - expect) <= 0.1,
               juce::String::formatted ("S3: with Space (Distance %.2f, low-pass at %.0f Hz) the output sits %+.3f samples late; that low-pass alone shifts the same clicks %+.3f: the scope shows the filter's real delay and nothing else",
                                        (double) d1, fc, lag, expect));
    }

    // ---- S4: the timebase is exact ----
    {
        auto tap = std::make_unique<Tap>();
        feedSame (*tap, sine (0.5, 1000.0, 0.5f, sr, 0.3));
        PitchReader pr;
        Frame f;
        const bool ok = capture (*tap, sr, 1.0, TriggerSource::Dry, pr, f);
        // Count rising crossings (located to a fraction of a sample) in the half-open window
        // (trigger, trigger + span]: 1 kHz at 1 ms/div is exactly 10 cycles, so exactly 10, the
        // last landing on the right edge of the screen.
        int crossings = 0;
        double lastAt = 0.0;
        for (int i = (int) f.triggerAt + 1; i < (int) f.dry.size(); ++i)
            if (f.dry[(size_t) i - 1] < 0.0f && f.dry[(size_t) i] >= 0.0f)
            {
                const double at = (i - 1) + (double) (-f.dry[(size_t) i - 1] / (f.dry[(size_t) i] - f.dry[(size_t) i - 1]));
                if (at > f.triggerAt + 0.5 && at <= f.triggerAt + f.span + 0.5) { ++crossings; lastAt = at; }
            }
        check (ok && std::abs (f.span - 480.0) < 1.0e-9 && crossings == 10 && std::abs (lastAt - (f.triggerAt + f.span)) < 0.01,
               juce::String::formatted ("S4: 1 ms/div at 48 kHz spans exactly 480 samples and a 1 kHz sine shows exactly 10 cycles (%d), the 10th crossing %.4f samples from the right edge",
                                        crossings, std::abs (lastAt - (f.triggerAt + f.span))));
        const double spd = samplesPerDivision (96000.0, 2.0);
        check (std::abs (spd - 192.0) < 1.0e-9 && std::abs (windowSamples (44100.0, 5.0) - 2205.0) < 1.0e-9,
               "S4: the timebase follows the sample rate (2 ms/div at 96 kHz = 192 samples, 5 ms/div at 44.1 kHz = 220.5 samples/div)");
    }

    // ---- S5: the trigger lands on the true rising zero crossing, to a fraction of a sample ----
    {
        const double hz = 220.0, phase0 = 0.7;
        auto tap = std::make_unique<Tap>();
        auto x = sine (0.6, hz, 0.4f, sr, phase0);
        feedSame (*tap, x);
        PitchReader pr;
        Frame f;
        capture (*tap, sr, 2.0, TriggerSource::Dry, pr, f);
        // The capture is the newest f.dry.size() samples: absolute sample of index 0.
        const double absIndex0 = (double) (x.size() - f.dry.size());
        const double absT = absIndex0 + f.triggerAt;
        // Exact rising crossings: 2*pi*hz*t/sr + phase0 = 2*pi*k.
        const double k = std::round ((hz * absT / sr) + phase0 / twoPi);
        const double exact = (k - phase0 / twoPi) * sr / hz;
        const double err = std::abs (absT - exact);
        const float slope = sampleAt (f.dry.data(), (int) f.dry.size(), f.triggerAt + 0.5) - sampleAt (f.dry.data(), (int) f.dry.size(), f.triggerAt - 0.5);
        check (f.triggered && err < 0.01 && slope > 0.0f,
               juce::String::formatted ("S5: the trigger is a rising zero crossing %.4f samples from the exact one", err));

        // Successive frames, taken at arbitrary moments, draw the wave at the same phase.
        double worst = 0.0;
        for (int step : { 37, 211, 1000, 4097 })
        {
            const size_t before = x.size();
            const auto more = sine ((double) step / sr, hz, 0.4f, sr, phase0 + twoPi * hz * (double) before / sr);
            feedSame (*tap, more);
            x.insert (x.end(), more.begin(), more.end());
            Frame g;
            capture (*tap, sr, 2.0, TriggerSource::Dry, pr, g);
            for (int px = 0; px < 50; ++px)
            {
                const double off = px * 7.3;
                worst = std::max (worst, (double) std::abs (sampleAt (g.dry.data(), (int) g.dry.size(), g.triggerAt + off)
                                                           - sampleAt (f.dry.data(), (int) f.dry.size(), f.triggerAt + off)));
            }
        }
        check (worst < 0.004, juce::String::formatted ("S5: successive frames hold the same phase (largest difference %.4f FS on a 0.4 FS sine)", worst));

        // A ripple around zero does not fire the trigger.
        std::vector<float> ripple ((size_t) sr / 2);
        for (size_t i = 0; i < ripple.size(); ++i) ripple[i] = (i % 2 == 0 ? 0.01f : -0.01f) + 0.3f * (float) std::sin (twoPi * 5.0 * (double) i / sr);
        const double t = findRisingTrigger (ripple.data(), 2000, 1999, 0.1f);
        check (t < 0.0, "S5: a +-0.01 ripple riding near zero does not fire a trigger with 0.1 hysteresis");
    }

    // ---- S6: the pitch readout ----
    {
        struct Case { double hz; const char* name; int sampleRate; bool harmonic; };
        const Case cases[] = { { 220.0, "A3", 48000, false }, { 233.08, "A#3", 48000, false }, { 196.0, "G3", 48000, true },
                               { 440.0, "A4", 96000, false }, { 110.0, "A2", 44100, true } };
        for (const auto& c : cases)
        {
            auto tap = std::make_unique<Tap>();
            std::vector<float> x;
            if (c.harmonic) x = tone (0.5, c.hz, 0.6f);
            else x = sine (0.5, c.hz, 0.4f, c.sampleRate);
            if (c.harmonic && c.sampleRate != 48000)
            {
                x.assign ((size_t) (0.5 * c.sampleRate), 0.0f);
                for (size_t i = 0; i < x.size(); ++i)
                    for (int h = 1; h <= 8; ++h) x[i] += 0.3f / (float) h * (float) std::sin (twoPi * c.hz * h * (double) i / c.sampleRate);
            }
            feedSame (*tap, x);
            PitchReader pr;
            Frame f;
            capture (*tap, (double) c.sampleRate, 2.0, TriggerSource::Dry, pr, f);
            const double expectCents = 1200.0 * std::log2 (c.hz / 440.0) - 100.0 * std::round (12.0 * std::log2 (c.hz / 440.0));
            check (f.dryPitch.valid() && std::abs (f.dryPitch.hz - c.hz) < c.hz * 0.002 && noteName (f.dryPitch.note) == c.name
                       && std::abs (f.dryPitch.cents - expectCents) < 3.5,
                   juce::String::formatted ("S6: %.2f Hz %s at %d Hz reads %.2f Hz %s %+.1f cents (exact %+.1f)", c.hz, c.harmonic ? "harmonic tone" : "sine",
                                            c.sampleRate, (double) f.dryPitch.hz, noteName (f.dryPitch.note).toRawUTF8(), (double) f.dryPitch.cents, expectCents));
        }
        auto tap = std::make_unique<Tap>();
        feedSame (*tap, std::vector<float> ((size_t) sr / 2, 0.0f));
        PitchReader pr;
        Frame f;
        capture (*tap, sr, 2.0, TriggerSource::Dry, pr, f);
        check (! f.dryPitch.valid() && ! f.triggered && ! f.dryLevels.hasSignal(), "S6: silence shows no pitch, no level and no trigger");
    }

    // ---- S7: crest factor and RMS ----
    {
        auto tap = std::make_unique<Tap>();
        auto s = sine (0.5, 1000.0, 0.5f, sr, 0.1);
        std::vector<float> square (s.size());
        for (size_t i = 0; i < s.size(); ++i) square[i] = s[i] >= 0.0f ? 0.25f : -0.25f;
        feed (*tap, s, square);
        PitchReader pr;
        Frame f;
        capture (*tap, sr, 2.0, TriggerSource::Dry, pr, f);
        check (std::abs (f.dryLevels.crestDb() - 3.0103f) < 0.02f && std::abs (f.dryLevels.rmsDb() - (-9.0309f)) < 0.02f,
               juce::String::formatted ("S7: a 0.5 FS sine reads crest %.3f dB (3.010) and RMS %.3f dBFS (-9.031)", (double) f.dryLevels.crestDb(), (double) f.dryLevels.rmsDb()));
        check (std::abs (f.outLevels.crestDb()) < 0.01f && std::abs (f.outLevels.rmsDb() - (-12.0412f)) < 0.01f,
               juce::String::formatted ("S7: a 0.25 FS square reads crest %.3f dB (0) and RMS %.3f dBFS (-12.041)", (double) f.outLevels.crestDb(), (double) f.outLevels.rmsDb()));
    }

    // ---- S8: drawing ----
    {
        std::vector<float> x (4800, 0.0f);
        x[2345] = 0.9f;   // one sample
        std::vector<Column> cols;
        columns (x.data(), (int) x.size(), 0.0, 4800.0 / 662.0, 662, cols);
        float top = 0.0f;
        for (auto& c : cols) top = std::max (top, c.hi);
        check (! (top < 0.9f) && ! (top > 0.9f), "S8: a one-sample peak survives when 7.25 samples share a pixel column");
        std::vector<float> ramp { 0.0f, 1.0f };
        columns (ramp.data(), 2, 0.0, 0.25, 4, cols);
        check (std::abs (cols[1].lo - 0.25f) < 1.0e-6f && std::abs (cols[3].hi - 0.75f) < 1.0e-6f,
               "S8: below one sample per pixel the trace is interpolated between the real samples");
        const float h = 400.0f;
        check (std::abs (valueToY (1.0f, 0.25f, h) - 0.0f) < 1.0e-4f && std::abs (valueToY (-0.5f, 0.25f, h) - 300.0f) < 1.0e-4f
                   && std::abs (valueToY (0.0f, 0.1f, h) - 200.0f) < 1.0e-4f,
               "S8: at 0.25 FS/div, 0 dBFS sits exactly 4 divisions above the centre line and -0.5 FS 2 below");
    }

    // ---- S9: the ring never hands out a half-overwritten copy ----
    {
        const auto cap = (std::uint64_t) Tap::capacity;
        check (Tap::intact (1000, 1000 + cap - 1) && ! Tap::intact (1000, 1000 + cap) && ! Tap::intact (0, cap + 5),
               "S9: a copy is intact only while the writer has not reached its first slot again");
        auto tap = std::make_unique<Tap>();
        std::vector<float> a (100), b (100);
        check (! tap->copyLatest (a.data(), b.data(), 100), "S9: no frame before enough samples were written");
        std::vector<float> ramp ((size_t) Tap::capacity + 777);
        for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = (float) (i % 100000) * 1.0e-5f;
        feed (*tap, ramp, ramp);
        std::vector<float> d (5000), o (5000);
        const bool ok = tap->copyLatest (d.data(), o.data(), 5000);
        bool order = ok;
        for (int i = 0; i < 5000; ++i) order = order && std::memcmp (&d[(size_t) i], &ramp[ramp.size() - 5000 + (size_t) i], sizeof (float)) == 0;
        check (order, "S9: after the ring wraps, the newest samples come back oldest first and unchanged");
    }

    // ---- S10: the panel in the editor ----
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::bypass, 1.0f);
        setParam (p, pid::abMatch, 0.0f);
        render512 (p, tone (1.0, 220.0, 0.6f));
        std::unique_ptr<VocalEngineEditor> ed (dynamic_cast<VocalEngineEditor*> (p.createEditor()));
        std::function<juce::Component* (juce::Component*, const std::function<bool (juce::Component*)>&)> findIn;
        findIn = [&findIn] (juce::Component* c, const std::function<bool (juce::Component*)>& m) -> juce::Component*
        {
            if (m (c)) return c;
            for (auto* ch : c->getChildren()) if (auto* r = findIn (ch, m)) return r;
            return nullptr;
        };
        auto* scopeButton = dynamic_cast<juce::Button*> (findIn (ed.get(), [] (juce::Component* c)
        { auto* b = dynamic_cast<juce::Button*> (c); return b != nullptr && b->getButtonText() == "Scope"; }));
        auto* panel = dynamic_cast<ve::ui::ScopePanel*> (findIn (ed.get(), [] (juce::Component* c) { return dynamic_cast<ve::ui::ScopePanel*> (c) != nullptr; }));
        const bool hiddenFirst = panel != nullptr && ! panel->isVisible();
        if (scopeButton != nullptr) scopeButton->triggerClick();
        juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
        bool shown = panel != nullptr && panel->isVisible() && panel->getWidth() > 400;
        juce::String readout, header;
        if (panel != nullptr)
        {
            panel->refresh();
            readout = panel->screenForTests().readoutText();
            header = panel->screenForTests().headerText();
        }
        check (hiddenFirst && shown && readout.contains ("IN 220.0 Hz A3") && readout.contains ("OUT 220.0 Hz A3") && header.contains ("2 ms/div") && header.contains ("TRIG'D"),
               "S10: the Scope button opens the panel; bypassed, a 220 Hz tone reads 220.0 Hz A3 on both traces, triggered at 2 ms/div  [" + readout.replaceCharacter ('\n', ' ') + "]");
        if (scopeButton != nullptr) scopeButton->triggerClick();
        juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        check (panel != nullptr && ! panel->isVisible(), "S10: pressing Scope again closes the panel");
        ed.reset();
    }

    // ---- S11: the pitch view ----
    {
        // A voice gliding from A3 up to C4 over 2 s against an output held at A#3.
        auto tap = std::make_unique<Tap>();
        const int n = (int) (2.5 * sr);
        std::vector<float> dry ((size_t) n), out ((size_t) n);
        double ph = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double t = i / sr;
            const double midi = 57.0 + 3.0 * std::min (1.0, t / 2.0);
            ph += 440.0 * std::exp2 ((midi - 69.0) / 12.0) / sr;
            dry[(size_t) i] = 0.4f * (float) std::sin (twoPi * ph);
            out[(size_t) i] = 0.4f * (float) std::sin (twoPi * 233.0819 * i / sr);
        }
        feed (*tap, dry, out);
        PitchTrail trail;
        trail.update (*tap, sr);
        // Each point is measured on the window ending at its time (4096 samples at 48 kHz): the
        // glide's mean pitch over that window is its pitch half a window earlier.
        PitchReader probe;
        probe.prepare (sr);
        const double lagSec = probe.windowLength() / sr / 2.0;
        float worstIn = 0.0f, worstOut = 0.0f;
        int checked = 0;
        for (int i = 0; i < trail.size(); ++i)
        {
            const auto& pt = trail.at (i);
            const double t = (double) pt.at / sr - lagSec;
            if (t < 0.1 || t > 1.9) continue;
            const double expect = 57.0 + 3.0 * t / 2.0;
            worstIn = std::max (worstIn, (float) std::abs ((pt.in - expect) * 100.0));
            worstOut = std::max (worstOut, std::abs ((pt.out - 58.0f) * 100.0f));
            ++checked;
        }
        check (checked > 150 && worstIn < 3.0f && worstOut < 1.0f && trail.hopSamples() == 480,
               juce::String::formatted ("S11: pitch view, a glide A3 -> C4 is traced within %.2f cents at %d points (10 ms apart) and the steady A#3 output within %.2f cents",
                                        (double) worstIn, checked, (double) worstOut));

        // Points sit at exact multiples of the hop, so they never drift between refreshes.
        bool grid = true;
        for (int i = 1; i < trail.size(); ++i) grid = grid && trail.at (i).at - trail.at (i - 1).at == 480 && trail.at (i).at % 480 == 0;
        const int before = trail.size();
        feed (*tap, std::vector<float> (9600, 0.0f), std::vector<float> (9600, 0.0f));
        trail.update (*tap, sr);
        check (grid && trail.size() == std::min (PitchTrail::points, before + 20) && trail.at (trail.size() - 1).in < 0.0f && trail.at (trail.size() - 1).out < 0.0f,
               juce::String::formatted ("S11: points land every 480 samples on absolute multiples of the hop (%s); 9600 more samples (200 ms) add exactly 20 points (%d -> %d), and a window of silence is unvoiced (%.2f, %.2f)",
                                        grid ? "yes" : "no", before, trail.size(), (double) trail.at (trail.size() - 1).in, (double) trail.at (trail.size() - 1).out));
    }
    {
        // How far each trace sits from the key's notes: 230 Hz in, 233.08 Hz (A#3) out.
        auto tap = std::make_unique<Tap>();
        feed (*tap, sine (2.5, 230.0, 0.4f, sr), sine (2.5, 233.0819, 0.4f, sr));
        PitchTrail trail;
        trail.update (*tap, sr);
        std::array<bool, 12> chromatic; chromatic.fill (true);
        const auto d = trail.deviation (chromatic, 2.0);
        const double exactIn = 1200.0 * std::log2 (233.0819 / 230.0);
        std::array<bool, 12> cMajor {};
        for (int pc : { 0, 2, 4, 5, 7, 9, 11 }) cMajor[(size_t) pc] = true;
        const auto dc = trail.deviation (cMajor, 2.0);
        check (std::abs (d.in - exactIn) < 0.5 && d.out < 0.5f && d.inPoints >= 190 && std::abs (dc.out - 100.0f) < 0.5f,
               juce::String::formatted ("S11: off-key, chromatic: 230 Hz reads %.2f cents (exact %.2f), A#3 reads %.2f; in C major A#3 is %.2f cents from A or B (100)",
                                        (double) d.in, exactIn, (double) d.out, (double) dc.out));
        trail.setReference (432.0);
        trail.clear();
        auto tap2 = std::make_unique<Tap>();
        feedSame (*tap2, sine (1.0, 432.0, 0.4f, sr));
        trail.update (*tap2, sr);
        const auto d2 = trail.deviation (chromatic, 0.5);
        check (d2.in < 0.5f && std::abs (trail.at (trail.size() - 1).in - 69.0f) < 0.01f,
               juce::String::formatted ("S11: at A4 = 432 Hz a 432 Hz voice reads A4 exactly (%.3f, %.2f cents off key)", (double) trail.at (trail.size() - 1).in, (double) d2.in));
    }
    {
        // The plugin end to end: a 230 Hz voice comes out at 230 Hz (nothing is tuned, even with
        // every Motion mode's knob up), and the pitch view shows both 23 cents above A#3.
        VocalEngineProcessor p;
        p.loadPreset (2);
        setParam (p, knobIds[Motion], 1.0f);
        setParam (p, modeIds[Motion], (float) MotionTremolo);
        setParam (p, pid::key, 0.0f);
        setParam (p, pid::scale, 0.0f);
        setParam (p, modeIds[Layers], (float) LayersOff);
        setParam (p, knobIds[Space], 0.0f);
        setParam (p, knobIds[Texture], 0.0f);
        setParam (p, pid::expression, 0.0f);
        render512 (p, tone (3.0, 230.0, 0.4f));
        std::unique_ptr<VocalEngineEditor> ed (dynamic_cast<VocalEngineEditor*> (p.createEditor()));
        std::function<juce::Component* (juce::Component*)> findPanel = [&findPanel] (juce::Component* c) -> juce::Component*
        {
            if (dynamic_cast<ve::ui::ScopePanel*> (c) != nullptr) return c;
            for (auto* ch : c->getChildren()) if (auto* r = findPanel (ch)) return r;
            return nullptr;
        };
        auto* panel = dynamic_cast<ve::ui::ScopePanel*> (findPanel (ed.get()));
        juce::String header, readout;
        float devIn = -1.0f, devOut = -1.0f;
        if (panel != nullptr)
        {
            panel->setPitchViewForTests (true);
            panel->refresh();
            header = panel->screenForTests().headerText();
            readout = panel->screenForTests().readoutText();
            std::array<bool, 12> chromatic; chromatic.fill (true);
            const auto d = panel->trailForTests().deviation (chromatic, 2.0);
            devIn = d.in; devOut = d.out;
            if (auto dir = juce::SystemStats::getEnvironmentVariable ("VE_SNAPSHOT_DIR", {}); dir.isNotEmpty())
            {
                ed->setSize (1280, 720);
                juce::Component* button = nullptr;
                std::function<void (juce::Component*)> walkFind = [&] (juce::Component* c)
                { if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getButtonText() == "Scope") button = c; for (auto* ch : c->getChildren()) walkFind (ch); };
                walkFind (ed.get());
                if (auto* b = dynamic_cast<juce::Button*> (button)) b->triggerClick();
                juce::MessageManager::getInstance()->runDispatchLoopUntil (30);
                panel->refresh();
                juce::File f (dir + "/scope-pitch.png");
                f.deleteFile();
                juce::FileOutputStream os (f);
                juce::PNGImageFormat().writeImageToStream (ed->createComponentSnapshot (ed->getLocalBounds()), os);
            }
        }
        check (header.startsWith ("PITCH") && header.contains ("KEY C CHROMATIC") && readout.contains ("OUT 230.") && readout.contains ("A#3")
                   && devIn > 20.0f && devIn < 27.0f && std::abs (devOut - devIn) < 2.0f,
               juce::String::formatted ("S11: in the editor, a 230 Hz voice stays at 230 Hz (no pitch correction): the pitch view reads %.1f cents off key in, %.1f out  [", (double) devIn, (double) devOut)
                   + readout.replaceCharacter ('\n', ' ') + "]");
        ed.reset();
    }
}
