// Regression checks for the dsp fixes from REVIEW-v0.3.md. Included inside main().
{
    std::printf ("== DSP fixes (REVIEW-v0.3 B5, A2-A9, minor, T1)\n");

    // Renders `input` with blocks from `next`, never letting a block cross a point in `points`;
    // at each point (a block boundary in every render) `apply (p, index)` runs first, as a host
    // applies automation between callbacks. Prepared at `maxBlock`, the same for every render.
    auto renderAutomated = [] (VocalEngineProcessor& p, const std::vector<float>& in, double rate, int maxBlock,
                               const std::function<int()>& next, const std::vector<size_t>& points,
                               const std::function<void (VocalEngineProcessor&, int)>& apply)
    {
        p.prepareToPlay (rate, maxBlock);
        juce::AudioBuffer<float> buffer (2, maxBlock);
        juce::MidiBuffer midi;
        Render r;
        r.left.resize (in.size());
        r.right.resize (in.size());
        size_t pos = 0, pi = 0;
        while (pos < in.size())
        {
            while (pi < points.size() && points[pi] <= pos) { if (points[pi] == pos) apply (p, (int) pi); ++pi; }
            size_t n = std::min ((size_t) next(), in.size() - pos);
            if (pi < points.size()) n = std::min (n, points[pi] - pos);
            n = std::min (n, (size_t) maxBlock);
            buffer.setSize (2, (int) n, false, false, true);
            for (int ch = 0; ch < 2; ++ch) std::copy (in.begin() + (long) pos, in.begin() + (long) (pos + n), buffer.getWritePointer (ch));
            p.processBlock (buffer, midi);
            std::copy (buffer.getReadPointer (0), buffer.getReadPointer (0) + n, r.left.begin() + (long) pos);
            std::copy (buffer.getReadPointer (1), buffer.getReadPointer (1) + n, r.right.begin() + (long) pos);
            pos += n;
        }
        return r;
    };
    const std::vector<size_t> noPoints;
    const std::function<void (VocalEngineProcessor&, int)> noEdit = [] (VocalEngineProcessor&, int) {};

    // A steady sine with one edit at 0.6 s, applied off the 32-sample grid (0.6 s + 13 samples),
    // in blocks of 256 split at the edit. Returns the click report around the edit.
    std::vector<float> steadySine ((size_t) (1.2 * sr));
    for (size_t i = 0; i < steadySine.size(); ++i) steadySine[i] = 0.35f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 220.0 * (double) i / sr);
    auto calmVoicing = [] (VocalEngineProcessor& p)
    {
        p.loadPreset (5);
        for (int k = 0; k < NumKnobs; ++k) setParam (p, knobIds[k], 0.15f);
        setParam (p, knobIds[Layers], 0.0f); setParam (p, knobIds[Space], 0.0f);
        setParam (p, pid::expression, 0.0f);
    };
    auto editClick = [&] (const std::function<void (VocalEngineProcessor&)>& setup, const std::function<void (VocalEngineProcessor&)>& edit)
    {
        VocalEngineProcessor p;
        calmVoicing (p);
        setup (p);
        const size_t editAt = (size_t) (0.6 * sr) + 13;
        const auto r = renderAutomated (p, steadySine, sr, 1024, [] { return 256; }, { editAt },
                                        [&] (VocalEngineProcessor& q, int) { edit (q); });
        return clickAround (r, editAt);
    };
    auto clickText = [] (const char* what, const ClickReport& c)
    {
        return juce::String::formatted ("%s: largest 2nd difference %.4f within 60 ms (at %+.1f ms), %.4f in steady playback",
                                        what, c.edit, c.whenMs, c.steady);
    };

    // ---- B5: NaN / Inf input ------------------------------------------------------------
    {
        VocalEngineProcessor c;
        c.loadPreset (1);
        const auto in = phrases (2.0);
        const auto clean = render512 (c, in);
        const size_t from = (size_t) (0.6 * sr), to = (size_t) (1.5 * sr);
        const float cleanRms = rmsRange (clean.left, from, to);
        for (const float bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 1.0e30f })
        {
            VocalEngineProcessor p;
            p.loadPreset (1);
            auto poisoned = in;
            for (size_t k = 0; k < 8; ++k) poisoned[(size_t) (0.5 * sr) + k * 37] = bad;
            const auto r = render512 (p, poisoned);
            const float rms = rmsRange (r.left, from, to);
            check (allFinite (r) && rms > 0.5f * cleanRms && peak (r) <= Limiter::ceiling + 1.0e-6f,
                   juce::String::formatted ("B5: input with %g samples at 0.5 s: output finite, level 100 ms later %.1f dB vs clean %.1f dB",
                                            (double) bad, gainToDb (rms), gainToDb (cleanRms)));
        }
        // The limiter and the output guard must not pass on or store a non-finite sample.
        Limiter lim;
        lim.prepare (sr, 72);
        lim.setLookahead (72);
        float l[64], rr[64];
        bool limFinite = true;
        for (int b = 0; b < 8; ++b)
        {
            for (int i = 0; i < 64; ++i) { l[i] = 0.3f * std::sin ((float) (b * 64 + i) * 0.05f); rr[i] = l[i]; }
            if (b == 2) { l[5] = std::numeric_limits<float>::quiet_NaN(); rr[9] = std::numeric_limits<float>::infinity(); }
            lim.process (l, rr, 64);
            for (int i = 0; i < 64; ++i) limFinite = limFinite && std::isfinite (l[i]) && std::isfinite (rr[i]);
        }
        sattari::rack::OutputGuard guard;
        guard.prepare (sr, 2);
        juce::AudioBuffer<float> gb (2, 32);
        for (int i = 0; i < 32; ++i) { gb.setSample (0, i, 0.2f); gb.setSample (1, i, 0.2f); }
        gb.setSample (0, 31, std::numeric_limits<float>::quiet_NaN());
        guard.output (gb);
        gb.clear();
        guard.dropout (gb);
        bool guardFinite = true;
        for (int i = 0; i < 32; ++i) guardFinite = guardFinite && std::isfinite (gb.getSample (0, i)) && std::isfinite (gb.getSample (1, i));
        check (limFinite && guardFinite, juce::String ("B5: limiter output finite after NaN/Inf (") + (limFinite ? "yes" : "no")
                                             + "), output guard does not hold a NaN (" + (guardFinite ? "yes" : "no") + ")");
    }

    // ---- A2: automated rack controls are bit-exact across host block sizes ----------------
    {
        auto setupRack = [] (VocalEngineProcessor& p)
        {
            p.loadPreset (1);
            p.selectModule (6, ve::rack::comp);
            p.selectModule (7, ve::rack::eq);
            p.setMappingTarget (0, 0, 6 * ve::rack::macroControls + 1);
        };
        const auto in = phrases (6.0);
        std::vector<size_t> points;
        for (size_t at = 4801; at < in.size(); at += 1499 + (points.size() % 7) * 113) points.push_back (at);
        auto automation = [] (VocalEngineProcessor& p, int index)
        {
            juce::Random rng (1000 + index);
            setParam (p, ve::rack::controlId (6, 0).toRawUTF8(), rng.nextFloat());
            setParam (p, ve::rack::controlId (6, 2).toRawUTF8(), rng.nextFloat());
            setParam (p, ve::rack::controlId (7, 1).toRawUTF8(), rng.nextFloat());
            setParam (p, ve::rack::macroId (0).toRawUTF8(), rng.nextFloat());
            if (index % 5 == 2) setParam (p, ve::rack::slotId (2, "bypass").toRawUTF8(), (float) ((index / 5) % 2));
            if (index % 7 == 3) setParam (p, ve::rack::slotId (6, "bypass").toRawUTF8(), (float) ((index / 7) % 2));
        };
        VocalEngineProcessor a, b;
        setupRack (a); setupRack (b);
        const auto ra = renderAutomated (a, in, sr, 1024, [] { return 512; }, points, automation);
        juce::Random rng (21);
        const auto rb = renderAutomated (b, in, sr, 1024, [&rng] { return 1 + rng.nextInt (700); }, points, automation);
        const float diff = maxDifference (ra, rb);
        check (diff == 0.0f && allFinite (ra),
               juce::String::formatted ("A2: rack controls, a macro and slot bypasses automated %d times off the grid: blocks of 512 vs random 1-700, max difference %g",
                                        (int) points.size(), diff));
    }

    // ---- A3: a type change landing mid-chunk keeps Delay Throws firing --------------------
    {
        std::vector<float> in ((size_t) (0.6 * sr), 0.0f);
        for (int k = 0; k < 4; ++k)
        {
            const auto t = tone (0.7, 196.0 * std::exp2 (k / 12.0), 0.5f);
            in.insert (in.end(), t.begin(), t.end());
            in.resize (in.size() + (size_t) (0.7 * sr), 0.0f);
        }
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Drowned Ad-Libs"));
        setParam (p, modeIds[Space], (float) SpaceEcho);
        setParam (p, knobIds[Space], 0.7f);
        // Small random blocks, so the swap (which completes when the old module has faded
        // out) almost surely lands inside a 32-sample chunk.
        juce::Random rng (5);
        const auto r = renderAutomated (p, in, sr, 1024, [&rng] { return 1 + rng.nextInt (37); }, { 4801, 14417 },
                                        [] (VocalEngineProcessor& q, int index) { q.selectModule (5, index == 0 ? ve::rack::eq : ve::rack::space); });
        const int throws = p.liveView.load().throws;
        check (throws >= 3 && allFinite (r),
               juce::String::formatted ("A3: Space swapped out and back mid-chunk, random 1-37 sample blocks: %d Delay Throws fired after 4 phrases in Echo mode", throws));
    }

    // ---- A4: a bypassed Layers slot contributes nothing to the reverb and delay -----------
    {
        auto harmonyEnergy = [&] (bool bypassLayers)
        {
            VocalEngineProcessor p;
            p.loadPreset (presetIndex ("Harmonic Backing"));
            setParam (p, pid::key, 0.0f);
            setParam (p, pid::scale, 1.0f);
            setParam (p, knobIds[Layers], 0.8f);
            setParam (p, knobIds[Space], 0.9f);
            setParam (p, modeIds[Space], (float) SpaceHall);
            setParam (p, pid::expression, 0.0f);
            if (bypassLayers) p.setSlotBypass (4, true);
            const auto r = render512 (p, tone (3.0, 220.0, 0.4f));
            const size_t from = (size_t) (1.5 * sr), to = (size_t) (2.9 * sr);
            return std::make_pair (goertzel (r.left, from, to, 261.63), goertzel (r.left, from, to, 220.0));
        };
        const auto active = harmonyEnergy (false), bypassed = harmonyEnergy (true);
        check (bypassed.first < 0.05 * active.first && bypassed.second > 0.1 * active.second,
               juce::String::formatted ("A4: Layers bypassed: harmony (C4) energy %.2e vs %.2e with Layers on (lead %.2e vs %.2e)",
                                        bypassed.first, active.first, bypassed.second, active.second));

        // Toggling the bypass fades the sends with the slot (no step in the returns).
        const auto c = editClick ([] (VocalEngineProcessor& p) { setParam (p, knobIds[Space], 0.9f); setParam (p, modeIds[Space], (float) SpaceHall);
                                                                 setParam (p, modeIds[Layers], (float) LayersDouble); setParam (p, knobIds[Layers], 0.6f); },
                                  [] (VocalEngineProcessor& p) { p.setSlotBypass (4, true); });
        check (c.ok(), clickText ("A4: Layers bypass with the reverb up, no click", c));
    }

    // ---- A5 / A6: Bus Strip cuts and drive ------------------------------------------------
    {
        const auto hi = editClick ([] (VocalEngineProcessor&) {}, [] (VocalEngineProcessor& p) { setParam (p, busId (BusLead, BusHighCut).toRawUTF8(), 1000.0f); });
        check (hi.ok(), clickText ("A5: Lead high cut switched in (20 kHz -> 1 kHz), no click", hi));
        const auto hiOut = editClick ([] (VocalEngineProcessor& p) { setParam (p, busId (BusLead, BusHighCut).toRawUTF8(), 1000.0f); },
                                      [] (VocalEngineProcessor& p) { setParam (p, busId (BusLead, BusHighCut).toRawUTF8(), 20000.0f); });
        check (hiOut.ok(), clickText ("A5: Lead high cut switched out (1 kHz -> 20 kHz), no click", hiOut));
        const auto lo = editClick ([] (VocalEngineProcessor&) {}, [] (VocalEngineProcessor& p) { setParam (p, busId (BusLead, BusLowCut).toRawUTF8(), 400.0f); });
        check (lo.ok(), clickText ("A5: Lead low cut switched in (20 Hz -> 400 Hz), no click", lo));
        const auto drive = editClick ([] (VocalEngineProcessor&) {}, [] (VocalEngineProcessor& p) { setParam (p, busId (BusLead, BusDrive).toRawUTF8(), 0.6f); });
        check (drive.ok(), clickText ("A6: Lead drive turned on (0 -> 0.6), no click", drive));

        // Small-signal level with drive: unity (within 1 dB) at every drive setting.
        BusStrip strip;
        strip.prepare (sr);
        float worst = 0.0f;
        for (const float d : { 0.0005f, 0.002f, 0.1f, 0.5f, 1.0f })
        {
            BusSettings s;
            s.drive = d;
            strip.reset();
            strip.set (s, true);
            double eIn = 0, eOut = 0;
            for (int b = 0; b < 200; ++b)
            {
                float l[32], r[32];
                for (int i = 0; i < 32; ++i) l[i] = r[i] = 0.01f * std::sin ((float) (b * 32 + i) * 0.0288f);
                if (b >= 50) for (int i = 0; i < 32; ++i) eIn += (double) l[i] * l[i];
                strip.process (l, r, 32);
                if (b >= 50) for (int i = 0; i < 32; ++i) eOut += (double) l[i] * l[i];
            }
            worst = std::max (worst, std::abs (10.0f * std::log10 ((float) (eOut / eIn))));
        }
        check (worst < 1.0f, juce::String::formatted ("A6: Bus drive keeps a -40 dBFS signal at unity: worst level change %.2f dB over drive 0.0005-1", worst));
    }

    // ---- A7: Tracking <-> Mix mid-stream -------------------------------------------------
    {
        const auto toMix = editClick ([] (VocalEngineProcessor& p) { setParam (p, pid::quality, (float) QualityTracking); },
                                      [] (VocalEngineProcessor& p) { setParam (p, pid::quality, (float) QualityMix); });
        check (toMix.ok(), clickText ("A7: quality Tracking -> Mix mid-stream, no click", toMix));
        const auto toTracking = editClick ([] (VocalEngineProcessor& p) { setParam (p, pid::quality, (float) QualityMix); },
                                           [] (VocalEngineProcessor& p) { setParam (p, pid::quality, (float) QualityTracking); });
        check (toTracking.ok(), clickText ("A7: quality Mix -> Tracking mid-stream, no click", toTracking));
        VocalEngineProcessor p;
        calmVoicing (p);
        setParam (p, pid::quality, (float) QualityTracking);
        render512 (p, tone (0.5, 220.0, 0.3f));
        setParam (p, pid::quality, (float) QualityMix);
        juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
        for (int b = 0; b < 40; ++b) { block.clear(); p.processBlock (block, midi); }
        check (p.getLatencyForQuality (QualityMix) > p.getLatencyForQuality (QualityTracking),
               juce::String::formatted ("A7: after the switch the Mix latency is reported (%d samples)", p.getLatencyForQuality (QualityMix)));
    }

    // ---- A8: Space at 0 is fully dry --------------------------------------------------------
    {
        auto renderSpace = [&] (bool bypassSpace, float& delaySend, float& throwAmt)
        {
            // Psychedelic: Echo mode with throws. (Drowned Ad-Libs maps Distance to 0.3 at
            // Space 0 on purpose: a darker dry voice, not a send, so it is not used here.)
            VocalEngineProcessor p;
            p.loadPreset (presetIndex ("Psychedelic"));
            setParam (p, modeIds[Space], (float) SpaceEcho);
            setParam (p, knobIds[Space], 0.0f);
            setParam (p, pid::expression, 1.0f);
            setParam (p, detailId (Space, 2).toRawUTF8(), 1.0f);   // delay detail fully up
            setParam (p, detailId (Space, 0).toRawUTF8(), 1.0f);   // depth detail fully up
            if (bypassSpace) p.setSlotBypass (5, true);
            const auto r = render512 (p, tone (4.0, 220.0, 0.6f));
            const auto view = p.liveView.load();
            delaySend = at (view.settings, EP::DelaySend);
            throwAmt = at (view.settings, EP::ThrowAmount) + at (view.settings, EP::AtmosSend) + at (view.settings, EP::ReverbSend);
            return r;
        };
        float send = 0, other = 0, ignore = 0;
        const auto withSpace = renderSpace (false, send, other);
        const auto without = renderSpace (true, ignore, ignore);
        const float diff = maxDifference (withSpace, without);
        check (diff == 0.0f && send == 0.0f && other == 0.0f,
               juce::String::formatted ("A8: Space 0, Expression 100%%, details up, sustained note: Delay Send %g, other sends %g, max difference to Space bypassed %g",
                                        send, other, diff));
    }

    // ---- A9: bypass with A/B Match never boosts the dry signal ---------------------------------
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::abMatch, 1.0f);
        setParam (p, pid::inGain, 12.0f);   // processed side much louder than the dry input
        const auto in = tone (5.0, 220.0, 0.05f);
        float inPeak = 0.0f;
        for (float v : in) inPeak = std::max (inPeak, std::abs (v));
        const auto r = renderAutomated (p, in, sr, 1024, [] { return 512; }, { (size_t) (3.0 * sr) },
                                        [] (VocalEngineProcessor& q, int) { setParam (q, pid::bypass, 1.0f); });
        float outPeak = 0.0f;
        for (size_t i = (size_t) (3.5 * sr); i < r.left.size(); ++i) outPeak = std::max ({ outPeak, std::abs (r.left[i]), std::abs (r.right[i]) });
        check (outPeak <= inPeak * 1.0001f,
               juce::String::formatted ("A9: host bypass with A/B Match on a louder processed side: bypassed peak %.2f dB vs dry input peak %.2f dB",
                                        gainToDb (outPeak), gainToDb (inPeak)));
        // Settled host bypass is the input itself, delayed by the reported latency: no trace of
        // the processed signal (a smoother that stopped short of 1 once leaked ~3e-5 of it).
        const size_t lat = (size_t) p.getLatencySamples();
        float residual = 0.0f;
        for (size_t i = (size_t) (3.5 * sr); i < r.left.size(); ++i)
            residual = std::max ({ residual, std::abs (r.left[i] - in[i - lat]), std::abs (r.right[i] - in[i - lat]) });
        check (residual == 0.0f, juce::String::formatted ("A9: settled host bypass equals the input delayed by %d samples (max difference %g)", (int) lat, residual));
    }

    // ---- Minor: tail length, Learn My Voice -------------------------------------------------------
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Drowned Ad-Libs"));
        setParam (p, modeIds[Space], (float) SpaceEcho);
        setParam (p, knobIds[Space], 1.0f);
        render512 (p, tone (0.5, 220.0, 0.3f));
        const auto s = p.liveView.load().settings;
        // Echo: an eighth note at 120 bpm (no host tempo), feedback +0.1, clamped to 0.95.
        const double fb = std::min (0.95, (double) at (s, EP::DelayFeedback) + 0.1), delay = 0.25;
        const double ring = delay * (1.0 + std::log (1.0e-3) / std::log (fb));
        check (p.getTailLengthSeconds() >= ring,
               juce::String::formatted ("Tail length %.1f s covers the Echo ring-out to -60 dB (%.1f s at feedback %.2f)", p.getTailLengthSeconds(), ring, fb));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        p.prepareToPlay (sr, 512);
        juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi;
        int t = 0;
        auto run = [&] (double seconds)
        {
            for (int b = 0; b < (int) (seconds * sr / 512); ++b, ++t)
            {
                for (int i = 0; i < 512; ++i) { const float v = 0.2f * std::sin ((float) (t * 512 + i) * 0.03f); block.setSample (0, i, v); block.setSample (1, i, v); }
                p.processBlock (block, midi);
            }
        };
        juce::AudioBuffer<float> captured; double rate = 0;
        p.startVoiceCapture();
        run (2.0);
        const float early = p.voiceCaptureProgress();
        p.startVoiceCapture();   // re-arm mid-capture: starts again from the beginning
        const bool restarted = p.voiceCaptureProgress() < 0.01f && p.isCapturingVoice();
        run (5.0);
        const bool notYet = ! p.takeVoiceCapture (captured, rate);
        run (6.0);
        const bool done = p.takeVoiceCapture (captured, rate) && captured.getNumSamples() == (int) (sr * VocalEngineProcessor::voiceCaptureSeconds);
        const bool once = ! p.takeVoiceCapture (captured, rate);
        p.startVoiceCapture();
        run (1.0);
        p.prepareToPlay (sr, 512);   // re-prepare cancels a capture in progress
        const bool cancelled = ! p.isCapturingVoice() && ! p.takeVoiceCapture (captured, rate);
        check (early > 0.1f && restarted && notYet && done && once && cancelled,
               juce::String::formatted ("Learn My Voice: re-arm restarts (%d), completes after 10 s (%d, taken once %d), re-prepare cancels (%d)",
                                        (int) restarted, (int) (notYet && done), (int) once, (int) cancelled));
    }

    // ---- Radio/Dark low-pass keeps running, so a mode switch starts from primed state --------
    {
        // Natural for 1 s, then Dark, against a processor in Dark all along: the largest
        // difference in the first 128 samples after the switch. Measured 0.146 before (the
        // low-pass started from silence) and 0.025 with it kept running.
        PresenceProcessor a, c;
        a.prepare (sr); c.prepare (sr);
        a.set (80, 0, 0, 0, 0, 0.3f, PresenceNatural);
        c.set (80, 0, 0, 0, 0, 0.3f, PresenceDark);
        float x[32], y[32], err = 0.0f;
        int t = 0;
        for (int b = 0; b < 1504; ++b)
        {
            if (b == 1500) a.set (80, 0, 0, 0, 0, 0.3f, PresenceDark);
            for (int i = 0; i < 32; ++i, ++t) x[i] = y[i] = 0.3f * std::sin ((float) t * 0.0288f) + 0.1f * std::sin ((float) t * 0.9f);
            a.process (x, 32); c.process (y, 32);
            if (b >= 1500) for (int i = 0; i < 32; ++i) err = std::max (err, std::abs (x[i] - y[i]));
        }
        check (err < 0.06f, juce::String::formatted ("Presence Natural -> Dark starts from a primed low-pass: largest difference to Dark all along %.3f in the first 128 samples", err));
    }

    // ---- Determinism: sample rates x block sizes ----------------------------------------------------
    for (const double rate : { 44100.0, 96000.0 })
    {
        const auto in = phrasesAt (3.0, rate);
        for (const int preset : { 1, presetIndex ("Experimental Vox") })
        {
            VocalEngineProcessor ref;
            ref.loadPreset (preset);
            const auto rr = renderAutomated (ref, in, rate, 2048, [] { return 512; }, noPoints, noEdit);
            float worst = 0.0f;
            juce::String worstAt;
            for (const int block : { 1, 7, 31, 32, 33, 511, 2048 })
            {
                VocalEngineProcessor p;
                p.loadPreset (preset);
                const auto r = renderAutomated (p, in, rate, 2048, [block] { return block; }, noPoints, noEdit);
                const float d = maxDifference (rr, r);
                if (d > worst || worstAt.isEmpty()) { worst = std::max (worst, d); if (d > 0.0f || worstAt.isEmpty()) worstAt = juce::String (block); }
            }
            check (worst == 0.0f, juce::String::formatted ("Determinism %d Hz, %s: blocks 1/7/31/32/33/511/2048 vs 512, max difference %g (worst block %s)",
                                                           (int) rate, factoryPresets()[(size_t) preset].name.toRawUTF8(), worst, worstAt.toRawUTF8()));
        }
    }

    // ---- T1: the allocation probe sees malloc-family calls; the audio thread makes none --------
    {
#if VE_PROBE_MALLOC
        void* (*volatile doMalloc) (std::size_t) = &std::malloc;
        void* (*volatile doCalloc) (std::size_t, std::size_t) = &std::calloc;
        void* (*volatile doRealloc) (void*, std::size_t) = &std::realloc;
        allocationProbe::count = 0;
        allocationProbe::armed = true;
        void* a = doMalloc (100);
        const int afterMalloc = allocationProbe::count.load();
        void* b = doCalloc (4, 25);
        const int afterCalloc = allocationProbe::count.load();
        a = doRealloc (a, 4000);
        const int afterRealloc = allocationProbe::count.load();
        void* c = ::operator new (256, std::align_val_t (64));
        const int afterAligned = allocationProbe::count.load();
        allocationProbe::armed = false;
        std::free (a); std::free (b); ::operator delete (c, std::align_val_t (64));
        check (afterMalloc == 1 && afterCalloc == 2 && afterRealloc == 3 && afterAligned == 4,
               juce::String::formatted ("T1: probe self-test counts malloc %d, calloc %d, realloc %d, aligned new %d (cumulative)",
                                        afterMalloc, afterCalloc, afterRealloc, afterAligned));
#else
        std::printf ("     (malloc probe self-test needs Linux/glibc)\n");
#endif
        VocalEngineProcessor p;
        p.loadPreset (1);
        p.selectModule (6, ve::rack::comp);
        p.selectModule (7, ve::rack::eq);
        p.prepareToPlay (sr, 256);
        juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
        juce::Random rng (17);
        auto feed = [&] (int b) { for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < 256; ++i) block.setSample (ch, i, 0.3f * std::sin ((float) (b * 256 + i) * 0.04f)); };
        for (int b = 0; b < 40; ++b) { feed (b); p.processBlock (block, midi); }
        allocationProbe::count = 0;
        for (int b = 0; b < 600; ++b)
        {
            for (int k = 0; k < NumKnobs; ++k) setParam (p, knobIds[k], rng.nextFloat());
            setParam (p, ve::rack::controlId (6, rng.nextInt (8)).toRawUTF8(), rng.nextFloat());
            setParam (p, busId (BusLead, BusDrive).toRawUTF8(), rng.nextFloat());
            setParam (p, busId (BusLead, BusHighCut).toRawUTF8(), rng.nextBool() ? 20000.0f : 2000.0f);
            setParam (p, busId (BusLead, BusLowCut).toRawUTF8(), rng.nextBool() ? 20.0f : 300.0f);
            if (b % 60 == 10) setParam (p, pid::quality, (float) ((b / 60) % 2));
            if (b % 45 == 5) p.setSlotBypass (4, (b / 45) % 2 == 0);
            if (b % 80 == 40) p.selectModule (7, (b / 80) % 2 == 0 ? ve::rack::deess : ve::rack::eq);
            if (b % 100 == 50) setParam (p, pid::bypass, (float) ((b / 100) % 2));
            feed (b);
            if (b == 300) block.setSample (0, 17, std::numeric_limits<float>::quiet_NaN());
            const int n = 1 + rng.nextInt (256);
            // Motion: every mode (each switch fades out, resets and fades in), knob and shaping automated.
            if (b % 70 == 20) setParam (p, modeIds[Motion], (float) ((b / 70) % 5));
            if (b % 50 == 25) setParam (p, knobIds[Motion], rng.nextFloat());
            if (b % 90 == 30) setParam (p, detailId (Motion, (b / 90) % detailsPerKnob).toRawUTF8(), rng.nextFloat());
            midi.clear();
            if (b % 3 == 0) midi.addEvent (juce::MidiMessage::noteOn (1, 48 + rng.nextInt (24), (juce::uint8) 90), rng.nextInt (n));
            if (b % 4 == 1) midi.addEvent (juce::MidiMessage::noteOff (1, 48 + rng.nextInt (24)), rng.nextInt (n));
            if (b == 400) midi.addEvent (juce::MidiMessage::allNotesOff (1), 0);
            juce::AudioBuffer<float> view (block.getArrayOfWritePointers(), 2, n);
            allocationProbe::armed = true;
            p.processBlock (view, midi);
            allocationProbe::armed = false;
        }
        check (allocationProbe::count.load() == 0,
               juce::String::formatted ("T1: zero allocations (new, aligned new, malloc, calloc, realloc) in 600 callbacks of 1-256 samples with quality, bypass, Layers bypass, module swaps, bus cuts, drive and Motion mode/knob/shaping automated, MIDI notes (ignored) and a NaN input (%d counted)",
                                        allocationProbe::count.load()));
    }

    // ---- Motion: dry at mix 0, every mode finite and bounded, mode switches without a click ----
    {
        const auto sung = [] (double rate, double seconds)
        {
            std::vector<float> v ((size_t) (rate * seconds));
            for (size_t i = 0; i < v.size(); ++i)
            {
                const double t = (double) i / rate;
                v[i] = (float) (0.3 * std::sin (2.0 * juce::MathConstants<double>::pi * 196.0 * t)
                                + 0.1 * std::sin (2.0 * juce::MathConstants<double>::pi * 588.0 * t + 0.3));
            }
            return v;
        };
        const auto voice = sung (sr, 2.0);
        juce::StringArray problems;
        for (double rate : { 44100.0, 48000.0, 96000.0, 192000.0 })
        {
            const auto source = sung (rate, 1.0);
            const auto n = source.size();
            for (int mode = 0; mode < 5; ++mode)
            {
                MotionProcessor m;
                m.prepare (rate);
                m.setParams (mode, 3.0f, 1.0f, 0.9f, 0.0f);
                m.reset();
                std::vector<float> x (source), dry = x;
                for (size_t at = 0; at < n; at += 37) m.process (x.data() + at, (int) std::min<size_t> (37, n - at));
                if (x != dry) problems.add (juce::String::formatted ("%s at %.0f Hz with mix 0 is not the dry signal", modeChoices (Motion)[mode].toRawUTF8(), rate));

                m.setParams (mode, 12.0f, 1.0f, 0.9f, 1.0f);
                x = dry;
                float peak = 0.0f; bool finite = true;
                for (size_t at = 0; at < n; at += 64) m.process (x.data() + at, (int) std::min<size_t> (64, n - at));
                for (float v : x) { finite = finite && std::isfinite (v); peak = std::max (peak, std::abs (v)); }
                if (! finite || peak > 2.0f) problems.add (juce::String::formatted ("%s at %.0f Hz, everything at maximum: peak %.2f%s", modeChoices (Motion)[mode].toRawUTF8(), rate, peak, finite ? "" : " (non-finite)"));
            }
        }
        // Switching mode mid-note: the largest step between samples stays near the steepest
        // steady playing of any mode (the wet path fades out, switches, and fades back in).
        {
            MotionProcessor m;
            m.prepare (sr);
            m.setParams (MotionChorus, 0.8f, 0.6f, 0.3f, 1.0f);
            m.reset();
            std::vector<float> x (voice);
            float steadyStep = 0.0f, worstStep = 0.0f;
            const size_t block = 64;
            for (size_t at = 0; at < x.size(); at += block)
            {
                if (at > 0 && (at / block) % 300 == 0) m.setParams ((m.getMode() + 1) % 5, 0.8f, 0.6f, 0.3f, 1.0f);
                m.process (x.data() + at, (int) std::min (block, x.size() - at));
            }
            // The steepest any mode is when left running (and the dry signal itself).
            for (size_t i = 1; i < voice.size(); ++i) steadyStep = std::max (steadyStep, std::abs (voice[i] - voice[i - 1]));
            for (int md = 0; md < 5; ++md)
            {
                MotionProcessor q;
                q.prepare (sr);
                q.setParams (md, 0.8f, 0.6f, 0.3f, 1.0f);
                q.reset();
                auto y = voice;
                for (size_t a = 0; a < y.size(); a += block) q.process (y.data() + a, (int) std::min (block, y.size() - a));
                for (size_t i = 1; i < y.size(); ++i) steadyStep = std::max (steadyStep, std::abs (y[i] - y[i - 1]));
            }
            for (size_t i = 1; i < x.size(); ++i) worstStep = std::max (worstStep, std::abs (x[i] - x[i - 1]));
            if (worstStep > 1.25f * steadyStep) problems.add (juce::String::formatted ("mode switches: largest sample step %.4f vs %.4f in steady playing", worstStep, steadyStep));
        }
        check (problems.isEmpty(), "Motion: bit-identical to dry at mix 0, finite and bounded in every mode at 44.1-192 kHz with everything at maximum, no click on mode switches"
                                       + (problems.isEmpty() ? juce::String() : ": " + problems.joinIntoString ("; ")));
    }
}
