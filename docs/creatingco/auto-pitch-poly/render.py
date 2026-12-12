#!/usr/bin/env python3
"""Write the page: render.py OUTPUT [--mb SIZE --version 0.1.0-alpha.1]. Without --mb the download is marked as not open yet."""
import argparse, pathlib
a = argparse.ArgumentParser(); a.add_argument("output", type=pathlib.Path); a.add_argument("--mb", type=int); a.add_argument("--version", default="0.1.0-alpha.2")
a = a.parse_args()
base, name = "https://github.com/armonon/studio-downloads/releases", f"Sattari-Tuning-Alpha-{a.version}-mac"
specs = "Audio Unit and VST3, macOS 13.3 or newer, Apple silicon and Intel. You need a DAW such as Logic Pro or Ableton Live."
if a.mb:
    files = f"{base}/download/sattari-tuning-v{a.version}/{name}"
    get = (f'<a class="btn" href="{files}.dmg">Download for Mac</a>\n'
           f'    <p class="small">Free public alpha {a.version}, {a.mb} MB. Signed, and notarized by Apple. {specs}</p>')
    source = f'<a href="{files}-source.tar.gz">Source code</a><a href="{files}-SHA256.txt">Checksums</a>'
else:
    get = f'<span class="wait">Mac download opening soon</span>\n    <p class="small">The free public alpha is in final checks. {specs}</p>'
    source = ""
page = (pathlib.Path(__file__).parent / "index.html").read_text()
for mark, value in (("<!--DOWNLOAD-->", get), ("<!--SOURCE-->", source)):
    assert page.count(mark) == 1; page = page.replace(mark, value)
a.output.parent.mkdir(parents=True, exist_ok=True); a.output.write_text(page)
