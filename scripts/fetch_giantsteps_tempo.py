#!/usr/bin/env python3
"""Build a real-music TEMPO corpus for StemDeckCorpusGate from GiantSteps Tempo.

GiantSteps Tempo (Knees et al., ISMIR 2015; corrected by Schreiber & Mueller,
ISMIR 2018) labels 664 electronic-dance-music tracks from Beatport with tempo.
That is StemDeck's own genre. The labels are human:
  v1  annotations/tempo     - forum posts where users corrected Beatport's BPM
  v2  annotations_v2/tempo  - a crowdsourced tapping experiment (default)
They disagree by about 1 BPM on some tracks, so treat label precision as about
+-1 BPM. Both are written to the manifest, and v2 is the one graded.

The audio is the labels' original 2-minute Beatport previews (128 kbps MP3),
served by the dataset authors from www.cp.jku.at, with md5s published in the
dataset repo. It is copyrighted. It is used here for internal evaluation only,
lands in validation/giantsteps/ (gitignored), and must not be redistributed.

The previews are 2 minutes, not full tracks, and the manifest says so. That is
a real limit for long-range tests (drift, breakdowns, intros). For tempo
estimation it is the standard benchmark length.

Downloads:
  dataset repo zip   ~1 MB    (codeload.github.com: labels and md5s)
  664 previews       ~1 GB    (www.cp.jku.at, md5-verified, fetched one at a time)
Run with --dry-run first: it fetches only the repo zip and reports the labels.

Standard library only. Archive members are read by explicit name, never with
extractall.
"""
import argparse
import hashlib
import io
import json
import os
import re
import sys
import time
import urllib.request
import zipfile

REPO_ZIP = "https://codeload.github.com/GiantSteps/giantsteps-tempo-dataset/zip/refs/heads/master"
AUDIO_URL = "https://www.cp.jku.at/datasets/giantsteps/backup/{name}"
USER_AGENT = "corpus-fetch/1.0 (research evaluation)"


def log(msg):
    print(msg, flush=True)


def http_get(url):
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def md5_of(data):
    return hashlib.md5(data).hexdigest()


def read_repo(zip_bytes):
    """-> {track_id: {"v1": bpm|None, "v2": bpm|None, "md5": str, "name": "<id>.LOFI.mp3"}}"""
    tracks = {}
    with zipfile.ZipFile(io.BytesIO(zip_bytes)) as z:
        for n in z.namelist():
            m = re.search(r"/(annotations|annotations_v2)/tempo/(\d+)\.LOFI\.bpm$", n)
            if m:
                text = z.read(n).decode("utf-8", "replace").strip()
                try:
                    bpm = float(text.split()[0])
                except (ValueError, IndexError):
                    continue
                if not 30.0 <= bpm <= 300.0:
                    continue
                t = tracks.setdefault(int(m.group(2)), {})
                t["v1" if m.group(1) == "annotations" else "v2"] = bpm
                continue
            m = re.search(r"/md5/(\d+)\.LOFI\.md5$", n)
            if m:
                t = tracks.setdefault(int(m.group(1)), {})
                t["md5"] = z.read(n).decode("ascii", "replace").strip().split()[0].lower()
    for tid, t in tracks.items():
        t["name"] = f"{tid}.LOFI.mp3"
    return tracks


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    ap.add_argument("--out", default=os.path.join(root, "validation", "giantsteps"))
    ap.add_argument("--labels", choices=["v2", "v1"], default="v2",
                    help="which human labels to grade against (default v2, the crowdsourced correction)")
    ap.add_argument("--tracks", type=int, default=0, help="limit to the first N labelled tracks (0 = all)")
    ap.add_argument("--min-accuracy", type=float, default=0.5,
                    help="minimumTempoAccuracy (Accuracy1) written to the manifest")
    ap.add_argument("--delay", type=float, default=0.2, help="seconds between audio requests")
    ap.add_argument("--dry-run", action="store_true", help="fetch only the ~1 MB repo zip and report the labels")
    ap.add_argument("--local-audio", help="folder of audio you already have (<id>.wav or <id>.LOFI.mp3); "
                                         "matching tracks are used in place and not downloaded")
    ap.add_argument("--local-only", action="store_true",
                    help="with --local-audio: download nothing, grade only the tracks found locally")
    a = ap.parse_args()

    corpus = os.path.join(a.out, "corpus")
    audio = os.path.join(corpus, "audio")

    log("1/3 labels and md5s (dataset repo)")
    repo = read_repo(http_get(REPO_ZIP))
    usable = {tid: t for tid, t in repo.items() if t.get(a.labels) and t.get("md5")}
    both = [t for t in usable.values() if t.get("v1") and t.get("v2")]
    disagree = [t for t in both if abs(t["v1"] - t["v2"]) > 0.5 and abs(t["v1"] - t["v2"]) / t["v2"] < 0.2]
    log(f"  {len(repo)} ids, {len(usable)} with {a.labels} tempo + md5")
    log(f"  v1 and v2 differ by more than 0.5 BPM (same metrical level) on {len(disagree)} of {len(both)}")
    for tid in sorted(usable)[:5]:
        t = usable[tid]
        log(f"    e.g. {tid}: v1={t.get('v1')} v2={t.get('v2')}")
    if a.dry_run:
        log("dry run: stopping before the audio downloads")
        return

    log("2/3 audio previews (md5-verified)")
    os.makedirs(audio, exist_ok=True)
    ids = sorted(usable)
    if a.tracks > 0:
        ids = ids[: a.tracks]
    kept, failed = [], []
    paths = {}
    if a.local_audio:
        local = os.path.abspath(os.path.expanduser(a.local_audio))
        for tid in ids:
            for cand in (f"{tid}.wav", f"{tid}.LOFI.mp3", f"{tid}.mp3", f"{tid}.LOFI.wav"):
                if os.path.isfile(os.path.join(local, cand)):
                    paths[tid] = os.path.join(local, cand)
                    break
        log(f"  {len(paths)} tracks found in {local} (used in place, not md5-checked: they may be decoded copies)")
        if a.local_only:
            ids = [tid for tid in ids if tid in paths]
    for i, tid in enumerate(ids, 1):
        t = usable[tid]
        if tid in paths:
            kept.append(tid)
            continue
        dest = os.path.join(audio, t["name"])
        if os.path.exists(dest):
            with open(dest, "rb") as f:
                if md5_of(f.read()) == t["md5"]:
                    kept.append(tid)
                    continue
        try:
            data = http_get(AUDIO_URL.format(name=t["name"]))
        except Exception as e:  # noqa: BLE001 - report and carry on; the count is printed
            failed.append((tid, f"download: {e}"))
            continue
        if md5_of(data) != t["md5"]:
            failed.append((tid, "md5 mismatch"))
            continue
        with open(dest, "wb") as f:
            f.write(data)
        kept.append(tid)
        if i % 50 == 0:
            log(f"  {i}/{len(ids)}")
        time.sleep(a.delay)
    log(f"  kept {len(kept)}; failed {len(failed)}")
    for tid, why in failed[:10]:
        log(f"    {tid}: {why}")
    if not kept:
        raise SystemExit("no audio was fetched")

    log("3/3 manifest")
    tracks = []
    for tid in kept:
        t = usable[tid]
        ref = t[a.labels]
        entry = {
            "file": paths.get(tid, os.path.join("audio", t["name"])),
            "label": f"GiantSteps {tid}",
            "sourceType": "real_music",
            "expectedBpm": ref,
            # Per-track pass uses the Accuracy1 band, so a track's PASS/FAIL
            # line agrees with the corpus metric.
            "bpmTolerance": round(0.04 * ref, 3),
            "minimumDurationSeconds": 90.0,
        }
        other = "v1" if a.labels == "v2" else "v2"
        if t.get(other):
            entry["alternateBpm"] = t[other]
        tracks.append(entry)
    manifest = {
        "version": 1,
        "scope": "tempo",
        "minimumTempoAccuracy": a.min_accuracy,
        "minimumTracks": min(5, len(tracks)),
        "minimumMinutes": 20,
        "source": f"GiantSteps Tempo ({a.labels} labels, CC BY-SA 4.0); audio: 2-minute Beatport previews, "
                  "copyrighted, internal evaluation only. NOT full-length tracks.",
        "tracks": tracks,
    }
    with open(os.path.join(corpus, "corpus.json"), "w") as f:
        json.dump(manifest, f, indent=2)
    with open(os.path.join(corpus, "ATTRIBUTION.txt"), "w") as f:
        f.write("Tempo labels: GiantSteps Tempo, Knees et al. ISMIR 2015 (v1); Schreiber & Mueller ISMIR 2018 (v2).\n")
        f.write("Labels CC BY-SA 4.0: github.com/GiantSteps/giantsteps-tempo-dataset\n")
        f.write("Audio: Beatport 2-minute previews, copyright their owners. Internal evaluation only; do not redistribute.\n")
    log(f"wrote {len(tracks)} tracks -> {os.path.join(corpus, 'corpus.json')}")
    log(f"next: build/stemdeck/StemDeckCorpusGate {os.path.join(corpus, 'corpus.json')} report.json")


if __name__ == "__main__":
    sys.exit(main())
