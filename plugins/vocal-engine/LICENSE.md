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
| JUCE 8 (`third_party/JUCE`) | AGPLv3 | Plugin framework, UI, reverb |
| Steinberg VST3 SDK (inside JUCE) | MIT | VST3 format |
| Sattari Audio Core (`core/`) | Suite licence | Auto Pitch Extreme Live engine (Lock), the shared slot-rack engine, the shared Vocal modules |
| Rubber Band (`third_party/rubberband`) | GPLv2-or-later | Formant engine inside the shared Face and Glass Choir modules |

Rubber Band is GPLv2-or-later, so it may be combined with AGPLv3 code; the combined plugin
is distributed under AGPLv3.

## Open item for the suite owner

The repository's root `LICENSE` is still GPLv3. GPLv3 and AGPLv3 code may be combined, but
distributed binaries that include JUCE fall under AGPLv3, so the root `LICENSE` should be
updated suite-wide. That change is not made here.
