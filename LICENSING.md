# Sattari Audio — Licensing

**The entire Sattari Audio suite is distributed under the GNU General Public
License v3 (GPLv3).** See [`LICENSE`](LICENSE) for the full text.

## Why GPLv3 (and why the whole suite)

Three things drive this, and GPLv3 is the common denominator that satisfies them:

| Dependency | Its terms | Used by |
|---|---|---|
| **JUCE 8** (8.0.12) | Paid license **or** **AGPLv3** (JUCE 7 and older were GPLv3) | **every plugin** |
| **Rubber Band** | Commercial license **or** GPLv2-or-later | Auto Pitch, Songboard (StemDeck), Royal Chain |
| **Ableton Link** (4.1.1, with asio under the Boost licence) | Proprietary license **or** GPLv2-or-later | Songboard (tempo link) |
| **Code ported from Mixxx** | GPLv2-or-later only | Songboard (`SoftTakeover.h`) |

We are not holding a commercial JUCE or Rubber Band license, so:

- JUCE's open-source terms are the **AGPLv3**. GPLv3 section 13 allows combining our
  GPLv3 code with AGPLv3 code in one program. JUCE's part stays AGPLv3, and the
  source of the whole program must be offered.
- AGPLv3 section 13 adds one duty: if people use a modified version **over a network**,
  they must be offered its source too. Our plugins and apps are not network services,
  so this matters only if one ever becomes one.
- Rubber Band is "GPLv2 **or later**," which **includes GPLv3**, so the three time/pitch plugins are covered by the same GPLv3.

- Ableton Link is "GPLv2 or later" too, so the same holds for it.

There is therefore **one license for our own code** and no per-product carve-outs.

## What GPLv3 means in practice

GPLv3 does **not** stop you from selling the plugins. It changes *how*:

- **You may sell binaries.** Charge for prebuilt, signed, notarized installers; for
  presets, support, updates, bundles — anything.
- **You must offer the complete corresponding source** (under GPLv3) to anyone you
  give a binary to.
- **Recipients may redistribute** the binary and source freely, including for free.

So the durable business model is **convenience and trust, not exclusivity**: people
pay you for the packaged, supported, easy-to-install product even though the source
is open. (Ardour, Surge XT, Vital's engine, and many others ship this way.)

## What you must do when you distribute

1. Include `LICENSE` (GPLv3) with every distribution.
2. Make the **exact source** that produced the binary available to recipients
   (a public git tag/release is the easy way).
3. Keep the upstream license notices intact:
   - Rubber Band: `third_party/rubberband/COPYING`
   - JUCE: `third_party/JUCE/LICENSE.md`, and the texts of the libraries inside JUCE
   - For Songboard, `packaging/songboard/notices.txt` is the full list;
     `scripts/release_stemdeck.sh` copies it into every bundle and stops if one is missing.
4. Don't add further restrictions on top of GPLv3 (no "you may not redistribute" EULA).

## Splash screen

JUCE 8 has no splash screen: it ignores the `JUCE_DISPLAY_SPLASH_SCREEN=0` that
`cmake/SattariPlugin.cmake` still sets, and says so in a build warning.

## If you ever want closed-source / paid-exclusive

You would need to **buy** the relevant commercial licenses instead:
- A commercial **JUCE** license per developer (covers every plugin), and
- A commercial **Rubber Band** license (covers Auto Pitch, Songboard, Royal Chain) —
  or replace Rubber Band with a permissive engine such as Signalsmith Stretch (MIT), and
- **Ableton Link**: a licence from Ableton (link-devs@ableton.com), or build Songboard with
  `-DSTEMDECK_TEMPO_LINK=OFF`, and
- a rewrite of `plugins/stemdeck/src/SoftTakeover.h` from a plain description: it is
  ported from Mixxx, and neither licence above covers it.

Until then, GPLv3 is the license and closed-source distribution is not permitted.

## AI models are a separate question

The licences above cover code. The model files have their own terms, and some are not
cleared for commercial use: see
[`docs/release/MODEL-LICENCES.md`](docs/release/MODEL-LICENCES.md).

*This is a plain-language summary, not legal advice; `LICENSE` is the binding text.*
