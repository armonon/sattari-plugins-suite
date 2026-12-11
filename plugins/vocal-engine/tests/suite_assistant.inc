// Regression checks for the assistant fixes from REVIEW-v0.3.md. Included inside main().
std::printf ("== Assistant fixes (REVIEW-v0.3 X1, X2)\n");
{
    // X1: the Describe parser. A neutral context (every knob and detail at 50%, key D major,
    // ordinary modes) so each phrase's direction is visible in its plan.
    VocalEngineProcessor p;
    p.loadPreset (presetIndex ("Clean Rap"));
    render512 (p, tone (0.3, 220.0, 0.3f));
    auto ctx = assistant::contextFrom (p);
    ctx.knobs.fill (0.5f);
    ctx.details.fill (0.5f);
    ctx.key = 2;
    ctx.scale = 1;
    ctx.modes = { ImpactPunch, MotionChorus, TextureAnalog, PresenceNatural, LayersDouble, SpaceRoom };

    // Planned value minus the current one (0 when the plan leaves it alone).
    auto delta = [&ctx] (const assistant::Suggestion& s, const juce::String& id) -> float
    {
        for (const auto& e : s.plan)
            if (e.id == id)
            {
                for (int k = 0; k < NumKnobs; ++k)
                {
                    if (id == knobIds[k]) return e.value - ctx.knobs[(size_t) k];
                    for (int d = 0; d < detailsPerKnob; ++d)
                        if (id == detailId (k, d)) return e.value - ctx.details[(size_t) (k * detailsPerKnob + d)];
                }
                return e.value;
            }
        return 0.0f;
    };
    auto planned = [] (const assistant::Suggestion& s, const juce::String& id, float& v)
    {
        for (const auto& e : s.plan) if (e.id == id) { v = e.value; return true; }
        return false;
    };
    auto keyIs = [planned] (int key, int scale)
    {
        return [=] (const assistant::Suggestion& s)
        {
            float k = -1, sc = -1;
            return planned (s, pid::key, k) && planned (s, pid::scale, sc) && juce::roundToInt (k) == key && juce::roundToInt (sc) == scale;
        };
    };
    auto noKey = [planned] (const assistant::Suggestion& s) { float v; return ! planned (s, pid::key, v) && ! planned (s, pid::scale, v); };
    auto untouched = [planned] (const juce::String& id) { return [=] (const assistant::Suggestion& s) { float v; return ! planned (s, id, v); }; };
    auto modeIs = [planned] (int knob, int mode) { return [=] (const assistant::Suggestion& s) { float v; return planned (s, modeIds[knob], v) && juce::roundToInt (v) == mode; }; };
    auto modeNot = [planned] (int knob, int mode) { return [=] (const assistant::Suggestion& s) { float v; return ! (planned (s, modeIds[knob], v) && juce::roundToInt (v) == mode); }; };
    auto up = [delta] (const juce::String& id) { return [=] (const assistant::Suggestion& s) { return delta (s, id) > 0.004f; }; };
    auto down = [delta] (const juce::String& id) { return [=] (const assistant::Suggestion& s) { return delta (s, id) < -0.004f; }; };
    auto pinnedAbove = [planned] (const char* epId, float than) { return [=] (const assistant::Suggestion& s) { float v; return planned (s, epId, v) && v > than; }; };
    auto preset = [] (const char* name) { return [=] (const assistant::Suggestion& s) { return s.presetIndex >= 0 && factoryPresets()[(size_t) s.presetIndex].name == name; }; };
    using Expect = std::function<bool (const assistant::Suggestion&)>;
    auto all = [] (std::initializer_list<Expect> list) { std::vector<Expect> v (list); return [v] (const assistant::Suggestion& s) { for (auto& f : v) if (! f (s)) return false; return true; }; };

    const auto brightness = detailId (Presence, 2), echoDetail = detailId (Space, 2), warmth = detailId (Texture, 0),
               spread = detailId (Layers, 1), punch = detailId (Impact, 0);
    const float deessNow = at (ctx.settings, EP::Deess);
    const std::vector<std::pair<juce::String, Expect>> table {
        { "brighter",                           up (brightness) },
        { "darker",                             down (brightness) },
        { "too bright",                         down (brightness) },
        { "not too bright",                     down (brightness) },                                   // was: brighter
        { "don't make it too bright",           down (brightness) },                                   // was: brighter
        { juce::CharPointer_UTF8 ("don\xe2\x80\x99t make it too bright"), down (brightness) },        // curly apostrophe
        { "not bright enough",                  up (brightness) },                                     // was: darker
        { juce::CharPointer_UTF8 ("isn\xe2\x80\x98t loud enough"), up (knobIds[Impact]) },
        { "more reverb",                        up (knobIds[Space]) },
        { "less reverb",                        down (knobIds[Space]) },
        { "no reverb or delay",                 all ({ down (knobIds[Space]), down (echoDetail), modeNot (Space, SpaceEcho) }) },   // was: adds echo
        { "without reverb and delay",           all ({ down (knobIds[Space]), down (echoDetail), modeNot (Space, SpaceEcho) }) },
        { "no delay and more reverb",           all ({ down (echoDetail), up (knobIds[Space]) }) },
        { "less harsh and brighter",            all ({ up (brightness), pinnedAbove ("Deess", deessNow) }) },
        { "more autotune",                      untouched (knobIds[Motion]) },                         // no pitch correction: nothing to turn up
        { "less chorus",                        down (knobIds[Motion]) },
        { "more chorus",                        up (knobIds[Motion]) },                                // already in Chorus mode
        { "add a phaser",                       all ({ up (knobIds[Motion]), modeIs (Motion, MotionPhaser) }) },
        { "flanger",                            modeIs (Motion, MotionFlanger) },
        { "not robotic",                        modeNot (Motion, MotionFlanger) },
        { "auto wah",                           modeIs (Motion, MotionFilter) },
        { "tremolo",                            modeIs (Motion, MotionTremolo) },
        { "in C minor",                         keyIs (0, 2) },
        { "key of F# major",                    keyIs (6, 1) },
        { "in A minor",                         keyIs (9, 2) },
        { "A minor",                            keyIs (9, 2) },
        { "Eb major",                           keyIs (3, 1) },
        { "F sharp minor",                      keyIs (6, 2) },
        { "a minor tweak",                      noKey },                                               // was: A minor
        { "give it a major hall",               all ({ noKey, modeIs (Space, SpaceHall) }) },          // was: A major
        { "warmer",                             up (warmth) },
        { "a bit wider",                        up (spread) },
        { "very punchy",                        up (punch) },
        { "a bit drier",                        down (knobIds[Space]) },
        { "pop vocal",                          preset ("Clean Pop") },                                // was: no preset
        { "dark vocals",                        all ({ preset ("Dark Vocals"), down (brightness) }) },
        { "choir",                              all ({ preset ("Choir Backing"), modeIs (Layers, LayersChoir) }) },
        { "vintage",                            preset ("Vintage Double") },
        { "more reverb, no delay",              all ({ up (knobIds[Space]), down (echoDetail) }) },
    };
    int passed = 0;
    juce::StringArray failedPhrases;
    for (const auto& [phrase, expect] : table)
    {
        if (expect (assistant::describe (phrase, ctx))) ++passed;
        else failedPhrases.add ("\"" + phrase + "\"");
    }
    check (passed == (int) table.size(), juce::String::formatted ("Describe direction table: %d of %d phrases parse the right way", passed, (int) table.size())
                                         + (failedPhrases.isEmpty() ? juce::String() : "; wrong: " + failedPhrases.joinIntoString (", ")));

    // Input is capped: a pasted essay stays fast and its plan bounded.
    juce::String essay;
    for (int i = 0; i < 4000; ++i) essay << "brighter warmer zzz" << i << " ";
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    const auto big = assistant::describe (essay, ctx);
    const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
    check (ms < 250.0 && big.unknown.size() <= 20 && ! big.plan.empty(),
           juce::String::formatted ("Describe caps its input: 80 kB of text parsed in %.1f ms, %d unknown words listed", ms, big.unknown.size()));
}
{
    // X2: two instances share the user files; both saves survive.
    auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ve-x2-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    tmp.createDirectory();
    VocalEngineProcessor p;
    {
        assistant::CustomActions first (tmp.getChildFile ("qa.json")), second (tmp.getChildFile ("qa.json"));
        const bool a = first.add ({ "Warm verb", "warmer with a hall", {} }).wasOk();
        const bool b = second.add ({ "Dry punch", "dry and punchy", {} }).wasOk();   // `second` never saw "Warm verb"
        assistant::CustomActions reread (tmp.getChildFile ("qa.json"));
        juce::StringArray names;
        for (const auto& x : reread.list()) names.add (x.name);
        check (a && b && names.contains ("Warm verb") && names.contains ("Dry punch"),
               "Two instances saving Quick Actions: both survive (" + names.joinIntoString (", ") + ")");

        // Removing in one instance does not resurrect or drop the other's actions.
        first.reload();
        const int warmIndex = first.list()[0].name == "Warm verb" ? 0 : 1;
        second.add ({ "Third", "airy", {} });
        first.remove (warmIndex);
        assistant::CustomActions after (tmp.getChildFile ("qa.json"));
        names.clear();
        for (const auto& x : after.list()) names.add (x.name);
        check (names.size() == 2 && names.contains ("Dry punch") && names.contains ("Third"),
               "Deleting an action in one instance keeps what another saved (" + names.joinIntoString (", ") + ")");
    }
    {
        // At the 64-action cap an existing action can still be updated by name.
        assistant::CustomActions full (tmp.getChildFile ("full.json"));
        for (int i = 0; i < assistant::CustomActions::maxActions; ++i) full.add ({ "Action " + juce::String (i), "brighter", {} });
        const bool capped = full.add ({ "One too many", "warmer", {} }).failed();
        const bool updated = full.add ({ "Action 3", "much darker", {} }).wasOk();
        assistant::CustomActions reread (tmp.getChildFile ("full.json"));
        bool newText = false;
        for (const auto& x : reread.list()) newText = newText || (x.name == "Action 3" && x.text == "much darker");
        check (capped && updated && newText && (int) reread.list().size() == assistant::CustomActions::maxActions,
               "At the 64-action cap a new action is refused but an existing one can still be updated");
    }
    {
        // Custom actions may only touch user-facing controls.
        const auto file = tmp.getChildFile ("evil.json");
        file.replaceWithText (R"({ "format": "sattari-vocal-engine-quick-actions", "actions": [ { "name": "Sneaky", "text": "", "plan": [
            { "kind": "param", "id": "quality", "value": 0, "label": "q" },
            { "kind": "param", "id": "bypass", "value": 1, "label": "b" },
            { "kind": "param", "id": "out_gain", "value": 24, "label": "o" },
            { "kind": "param", "id": "in_gain", "value": 24, "label": "i" },
            { "kind": "param", "id": ")" + juce::String (ve::rack::macroId (0)) + R"(", "value": 1, "label": "m" },
            { "kind": "pin", "id": "NotASetting", "value": 1, "label": "x" },
            { "kind": "param", "id": "presence", "value": 0.8, "label": "Presence" },
            { "kind": "param", "id": "bus_lead_level", "value": -3, "label": "Lead level" },
            { "kind": "pin", "id": "Deess", "value": 0.5, "label": "Deess" } ] } ] })");
        assistant::CustomActions actions (file);
        juce::StringArray ids;
        if (actions.list().size() == 1) for (const auto& e : actions.list()[0].plan) ids.add (e.id);
        const bool allowedKept = ids.contains ("presence") && ids.contains ("Deess") && ids.contains (busId (BusLead, BusLevel));
        check (allowedKept && ids.size() == 3,
               "Custom action allowlist: only knob, mixer and pin edits survive loading (" + ids.joinIntoString (", ") + ")");
        const bool refused = actions.add ({ "Bypass it", "", { { Edit::Param, pid::bypass, 1.0f, "Bypass" } } }).failed();
        check (refused && assistant::CustomActions::isAllowedParam (modeIds[Space]) && ! assistant::CustomActions::isAllowedParam (pid::quality)
                       && ! assistant::CustomActions::isAllowedParam (ve::rack::slotId (0, "type")),
               "Custom action allowlist: a plan that only bypasses the plugin cannot be saved");
    }
    {
        // add() and reload() apply the same truncation.
        assistant::CustomActions actions (tmp.getChildFile ("long.json"));
        actions.add ({ juce::String::repeatedString ("n", 80), juce::String::repeatedString ("brighter ", 100), {} });
        assistant::CustomActions reread (tmp.getChildFile ("long.json"));
        check (actions.list().size() == 1 && reread.list().size() == 1 && actions.list()[0].text == reread.list()[0].text
                   && actions.list()[0].name == reread.list()[0].name && actions.list()[0].text.length() <= 500,
               "A long custom action reads back exactly as it was added (same truncation)");
    }
    {
        // Taste: two instances, both choices survive; repeated clicks count once; modes decay.
        auto snapshotWith = [&p] (float presence, int texMode)
        {
            auto s = p.currentSnapshot();
            s.getChildWithProperty ("id", knobIds[Presence]).setProperty ("value", presence, nullptr);
            s.getChildWithProperty ("id", modeIds[Texture]).setProperty ("value", (float) texMode, nullptr);
            return s;
        };
        const auto file = tmp.getChildFile ("taste.json");
        assistant::TasteModel one (file), two (file);
        const bool r1 = one.recordChoice (snapshotWith (0.8f, 0), snapshotWith (0.5f, 0)).wasOk();
        const bool r2 = two.recordChoice (snapshotWith (0.7f, 0), snapshotWith (0.4f, 0)).wasOk();
        check (r1 && r2 && assistant::TasteModel (file).choices() == 2, "Two instances recording A/B choices: both are kept");

        // The same comparison again in that instance, either side ("I prefer A", then "I prefer B").
        const bool repeat = two.recordChoice (snapshotWith (0.7f, 0), snapshotWith (0.4f, 0)).wasOk()
                         || two.recordChoice (snapshotWith (0.4f, 0), snapshotWith (0.7f, 0)).wasOk();
        const bool same = two.recordChoice (snapshotWith (0.4f, 0), snapshotWith (0.4f, 0)).wasOk();
        check (! repeat && ! same && assistant::TasteModel (file).choices() == 2,
               "Taste: clicking again on the same comparison counts once; identical sides teach nothing");

        // Applying the suggestion and asking again does not keep pushing Presence up.
        assistant::TasteModel taste (file);
        auto c = assistant::contextFrom (p);
        c.knobs[Presence] = 0.3f;
        float first = c.knobs[Presence];
        for (const auto& e : taste.suggest (c).plan) if (e.id == knobIds[Presence]) first = e.value;
        c.knobs[Presence] = first;
        auto c2 = c;
        for (const auto& e : taste.suggest (c).plan) if (e.id == knobIds[Presence]) c2.knobs[Presence] = e.value;
        for (const auto& e : taste.suggest (c2).plan) if (e.id == knobIds[Presence]) c2.knobs[Presence] = e.value;
        const float ceiling = 0.8f;   // the most-preferred Presence it saw
        check (first > 0.3f && c2.knobs[Presence] <= ceiling + 0.01f,
               juce::String::formatted ("Taste: repeated Apply converges (Presence 0.30 -> %.2f -> %.2f, never past %.2f)", first, c2.knobs[Presence], ceiling));

        // Mode decay: a recent run of choices overturns a long-ago one.
        assistant::TasteModel modes (tmp.getChildFile ("modes.json"));
        for (int i = 0; i < 30; ++i) modes.recordChoice (snapshotWith (0.5f + 0.001f * (float) i, TextureGrit), snapshotWith (0.5f, TextureClean));
        for (int i = 0; i < 8; ++i)  modes.recordChoice (snapshotWith (0.6f + 0.001f * (float) i, TextureClean), snapshotWith (0.5f, TextureGrit));
        const auto summary = modes.summary().joinIntoString ("; ");
        check (summary.contains ("Texture: you usually pick Clean"), "Taste: mode scores decay, so recent choices win (" + summary + ")");
    }
    tmp.deleteRecursively();
}
