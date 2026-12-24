#!/usr/bin/env bash
# Fetch Ableton Link (tempo link) into third_party/link, at one pinned release.
#
# Link is GPL-2.0-or-later, which fits this GPLv3 suite; selling a closed build would
# need Ableton's own licence. It is headers only, plus one library it carries (asio,
# Boost licence); 34 MB on disk, most of it asio's documentation and git history. Not kept in git: this script is how a fresh clone and CI
# get it. Without it StemDeck builds with tempo link left out.
set -euo pipefail
tag="Link-4.1.1"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
dest="$root/third_party/link"
if [[ -f "$dest/include/ableton/Link.hpp" ]]; then echo "Already there: $dest"; exit 0; fi
if [[ -e "$dest" ]]; then echo "$dest exists but is not Link. Move it away first." >&2; exit 1; fi
work="$(mktemp -d "$root/third_party/.link-XXXXXX")"
git clone --quiet --depth 1 --branch "$tag" https://github.com/Ableton/link.git "$work/link"
git -C "$work/link" submodule update --quiet --init --depth 1 modules/asio-standalone
mv "$work/link" "$dest"
rmdir "$work"
echo "Ableton Link $tag ($(git -C "$dest" rev-parse HEAD)) in $dest"
