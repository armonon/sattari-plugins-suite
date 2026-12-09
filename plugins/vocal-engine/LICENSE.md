# Sattari Vocal Engine licence

Sattari Vocal Engine is free software: you can redistribute it and/or modify it under the
terms of the GNU Affero General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later version.
Every source file here carries `SPDX-License-Identifier: AGPL-3.0-or-later`.

It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
full licence text at <https://www.gnu.org/licenses/agpl-3.0.txt>.

## Why AGPLv3

The suite is open source rather than commercially licensed (owner direction, Oct 11 2026,
in the repository's `LICENSING.md`). JUCE 8 is available under AGPLv3, so a plugin built
on it and distributed without a JUCE commercial licence must be AGPLv3 too.

## Third-party components

| Component | Licence | Used for |
| --- | --- | --- |
| JUCE 8 (`third_party/JUCE`) | AGPLv3 | Plugin framework, UI, audio file reading, oversampling |
| Sattari Audio Core (`core/`) | Suite licence (see the root `LICENSE` and `LICENSING.md`) | Auto Pitch Extreme Live engine (Lock), the shared slot-rack engine, the shared Vocal modules |
| Rubber Band (`third_party/rubberband`) | GPLv2-or-later, or commercial | Formant engine inside the shared Face and Glass Choir modules |

The reverb is Vocal Engine's own FDN (`src/dsp/Reverb.h`); no JUCE reverb is used.

Rubber Band is GPLv2 "or (at your option) any later version", so it is used here under
GPLv3, which may be combined with AGPLv3 code (GPLv3 section 13). The combined plugin is
distributed under AGPLv3.

### Components bundled inside JUCE that ship in the binaries

A binary release must carry these notices (texts are in `third_party/JUCE`, listed in its
`LICENSE.md`):

| Component | Licence | Why it is in the binary |
| --- | --- | --- |
| Steinberg VST3 SDK | MIT | VST3 format |
| AudioUnitSDK | Apache 2.0 | AU format (macOS) |
| FLAC | BSD | Match a Reference: FLAC files |
| Ogg Vorbis | BSD | Match a Reference: Ogg files |
| JUCE MP3 decoder | AGPLv3 (part of JUCE) | Match a Reference: MP3 files |
| pnglib, zlib | zlib | Images and compressed data |
| jpeglib | Independent JPEG Group | Image decoding |
| HarfBuzz | Old MIT | Text shaping |
| SheenBidi | Apache 2.0 | Bidirectional text |

Not used, so not shipped: AAX SDK, ASIO, Oboe, LV2, Box2D, CHOC/QuickJS, GLEW.

## Open item for the suite owner

The repository's root `LICENSE` is still GPLv3. GPLv3 and AGPLv3 code may be combined, but
distributed binaries that include JUCE fall under AGPLv3, so the root `LICENSE` should be
updated suite-wide. That change is not made here.
