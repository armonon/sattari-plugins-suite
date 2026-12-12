#!/usr/bin/env python3
"""Build a real-music KEY corpus for StemDeckCorpusGate from FMAK + FMA.

FMAK (Wong & Hernandez, Zenodo 10.5281/zenodo.10719860) labels key and mode for
5,489 Free Music Archive tracks. The labels are CC BY 4.0. The audio keeps the
licence each artist chose, so this script keeps ONLY tracks whose FMA licence
allows the use you select (default: no NonCommercial, no NoDerivatives), and
writes an attribution file alongside the manifest.

What it produces, under --out (default validation/fmak/):
  downloads/           the files fetched, checksum-verified (kept for re-runs)
  corpus/audio/        the selected full-length tracks
  corpus/corpus.json   a version-1 manifest with "scope": "key"
  corpus/ATTRIBUTION.txt  title / artist / licence / FMA track id per track

Then:
  build/stemdeck/StemDeckCorpusGate validation/fmak/corpus/corpus.json report.json

It certifies KEY accuracy only. FMAK has no tempo or meter labels, and the gate
says so in its verdict line.

Downloads (sizes from the Zenodo record and the FMA README):
  fma_keys_metadata.csv   273 kB   (Zenodo, md5-verified)
  fma_metadata.zip        342 MiB  (FMA: licences, durations, titles)
  one or more audio zips  1.7-5.0 GB each (Zenodo, md5-verified)
Run with --dry-run first: it fetches only the 273 kB label file and shows how
the columns were understood, before committing to the large downloads.

Standard library only. Downloaded archives are treated as untrusted: members
are matched by numeric track id and extracted by explicit name, never with
extractall, so a crafted path cannot escape the output folder.
"""
import argparse
import csv
import hashlib
import io
import json
import os
import re
import shutil
import sys
import urllib.request
import zipfile

# Real recordings the gate cannot grade: 1920s acoustic-era transfers with no
# energy above 8 kHz. StemDeckCorpusGate's generated-audio guard (hfEnergyRatio)
# refuses them as indistinguishable from synthetic tones, which is the guard doing
# its job, so they are excluded here by id with the reason, not by weakening it.
# Found on the first real run (110-124.zip, 2026-12-06).
EXCLUDED_TRACKS = {
    122713: "band-limited archival recording (Al Jolson, no energy above 8 kHz)",
    122883: "band-limited archival recording (Bessie Smith, no energy above 8 kHz)",
}

ZENODO = "https://zenodo.org/records/10719860/files/{name}?download=1"
FMA_METADATA_URL = "https://os.unil.cloud.switch.ch/fma/fma_metadata.zip"

# md5 checksums as listed on the Zenodo record.
ZENODO_MD5 = {
    "fma_keys_metadata.csv": "d80a03bc8659edc60e335bd7f6bdf12a",
    "000-019.zip": "b86f6414820c1422b2c6cdf87be1ef3a",
    "020-039.zip": "a2da8377fdbc1d3a1f54dd60aa7b8f9b",
    "040-049.zip": "d70babe5f66bdf3e821c42a8b8aafb9b",
    "050-059.zip": "f53fcba704fce27e5c7f3ec2532dcb44",
    "060-069.zip": "1520f067d7caaf0813780ff69bc4ba85",
    "070-079.zip": "186643746fcb1f4722a28d3eb9c6b99c",
    "080-089.zip": "8cf882609fc2f301621c2e9f9da03214",
    "090-099.zip": "84f0f036e3778ffd97c10b591f803d06",
    "100-109.zip": "4a307f019d3354064814f05d1dffa1e2",
    "110-124.zip": "88d7dbcca82189ed75b7baa5aa132fc1",
}

NOTE_PC = {"C": 0, "B#": 0, "C#": 1, "DB": 1, "D": 2, "D#": 3, "EB": 3, "E": 4, "FB": 4,
           "F": 5, "E#": 5, "F#": 6, "GB": 6, "G": 7, "G#": 8, "AB": 8, "A": 9,
           "A#": 10, "BB": 10, "B": 11, "CB": 11}


def log(*a):
    print(*a, flush=True)


def file_hash(path, algo):
    h = hashlib.new(algo)
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(url, dest, md5=None):
    """Download url -> dest unless dest already exists with the right checksum."""
    if os.path.exists(dest) and (md5 is None or file_hash(dest, "md5") == md5):
        log(f"  have {os.path.basename(dest)}")
        return dest
    tmp = dest + ".part"
    log(f"  fetching {url}")
    req = urllib.request.Request(url, headers={"User-Agent": "corpus-fetch/1.0"})
    with urllib.request.urlopen(req, timeout=60) as r, open(tmp, "wb") as out:
        total = int(r.headers.get("Content-Length") or 0)
        done = 0
        for chunk in iter(lambda: r.read(1 << 20), b""):
            out.write(chunk)
            done += len(chunk)
            if total:
                sys.stdout.write(f"\r    {done / 1e6:,.0f} / {total / 1e6:,.0f} MB")
                sys.stdout.flush()
        if total:
            sys.stdout.write("\n")
    if md5 is not None and file_hash(tmp, "md5") != md5:
        os.remove(tmp)
        raise SystemExit(f"checksum mismatch for {url}; refusing to use it")
    os.replace(tmp, dest)
    return dest


def parse_key(key_text, mode_text):
    """-> (pitch class 0=C, is_minor) or None. Accepts 'C#', 'Db', 'C# minor',
    'Am', ints (Spotify convention: key 0=C, mode 1=major / 0=minor)."""
    k = (key_text or "").strip()
    m = (mode_text or "").strip().lower()
    if not k:
        return None
    if re.fullmatch(r"-?\d+", k):
        pc = int(k)
        if pc < 0 or pc > 11:
            return None
        if m in ("1", "major", "maj"):
            return pc, False
        if m in ("0", "minor", "min"):
            return pc, True
        return None
    words = k.replace("_", " ").split()
    root = words[0].upper().replace("♯", "#").replace("♭", "B")
    rest = " ".join(words[1:]).lower() + " " + m
    if len(root) > 1 and root.endswith("M") and root[:-1] in NOTE_PC:   # 'AM' from 'Am'
        root, rest = root[:-1], rest + " minor"
    if root not in NOTE_PC:
        return None
    if "min" in rest or rest.strip() in ("0", "m"):
        return NOTE_PC[root], True
    if "maj" in rest or rest.strip() == "1":
        return NOTE_PC[root], False
    return None


def pick(fields, *candidates):
    low = {f.lower().strip(): f for f in fields}
    for c in candidates:
        if c in low:
            return low[c]
    for c in candidates:
        for k, f in low.items():
            if c in k:
                return f
    return None


def read_labels(path):
    with open(path, newline="", encoding="utf-8-sig") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise SystemExit("label file is empty")
    fields = rows[0].keys()
    id_col = pick(fields, "track_id", "fma_track_id", "fma_id", "track id", "id", "track")
    key_col = pick(fields, "key")
    mode_col = pick(fields, "mode")
    log(f"  label columns: {list(fields)}")
    log(f"  understood as: id={id_col!r} key={key_col!r} mode={mode_col!r}")
    if id_col is None or key_col is None:
        raise SystemExit("could not find the track-id and key columns; inspect the CSV and adjust pick()")
    labels, bad = {}, 0
    for r in rows:
        try:
            tid = int(float(r[id_col]))
        except (TypeError, ValueError):
            bad += 1
            continue
        k = parse_key(r.get(key_col), r.get(mode_col) if mode_col and mode_col != key_col else "")
        if k is None:
            bad += 1
            continue
        labels[tid] = k
    log(f"  {len(labels)} labelled tracks parsed, {bad} rows skipped")
    names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
    for tid, (pc, minor) in list(labels.items())[:5]:
        log(f"    e.g. track {tid}: {names[pc]} {'minor' if minor else 'major'}")
    return labels


def read_fma_tracks(metadata_zip):
    """FMA tracks.csv has a 3-row header: category, field, then 'track_id'."""
    with zipfile.ZipFile(metadata_zip) as z:
        member = next((n for n in z.namelist() if n.rsplit("/", 1)[-1] == "tracks.csv"), None)
        if member is None:
            raise SystemExit("tracks.csv not found in fma_metadata.zip")
        text = io.TextIOWrapper(z.open(member), encoding="utf-8", newline="")
        reader = csv.reader(text)
        top, sub = next(reader), next(reader)
        next(reader)
        cols = {}
        last_top = ""
        for i, (t, s) in enumerate(zip(top, sub)):
            last_top = t or last_top
            cols[(last_top, s)] = i
        need = {"license": ("track", "license"), "duration": ("track", "duration"),
                "title": ("track", "title"), "artist": ("artist", "name")}
        idx = {k: cols.get(v) for k, v in need.items()}
        if idx["license"] is None or idx["duration"] is None:
            raise SystemExit(f"unexpected tracks.csv header; found {sorted(cols)[:20]}...")
        out = {}
        for row in reader:
            try:
                tid = int(row[0])
            except (ValueError, IndexError):
                continue
            g = lambda k: row[idx[k]] if idx[k] is not None and idx[k] < len(row) else ""
            try:
                dur = float(g("duration") or 0)
            except ValueError:
                dur = 0.0
            out[tid] = {"license": g("license"), "duration": dur, "title": g("title"), "artist": g("artist")}
        return out


def licence_ok(text, allow_nc, allow_nd):
    t = (text or "").lower()
    if not t:
        return False
    if ("noncommercial" in t or "non-commercial" in t or "non commercial" in t) and not allow_nc:
        return False
    if ("noderiv" in t or "no deriv" in t or "no-deriv" in t) and not allow_nd:
        return False
    return any(w in t for w in ("attribution", "cc0", "public domain", "free art", "creative commons"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    ap.add_argument("--out", default=os.path.join(root, "validation", "fmak"))
    ap.add_argument("--zips", nargs="+", default=["110-124.zip"],
                    help="Zenodo audio archives to use (default: the smallest, 1.7 GB)")
    ap.add_argument("--tracks", type=int, default=60, help="how many tracks to keep")
    ap.add_argument("--min-seconds", type=float, default=120.0)
    ap.add_argument("--min-accuracy", type=float, default=0.5,
                    help="minimumKeyAccuracy written to the manifest")
    ap.add_argument("--allow-nc", action="store_true", help="also keep NonCommercial-licensed tracks")
    ap.add_argument("--allow-nd", action="store_true", help="also keep NoDerivatives-licensed tracks")
    ap.add_argument("--dry-run", action="store_true",
                    help="fetch only the 273 kB label file and report how it was parsed")
    a = ap.parse_args()

    for z in a.zips:
        if z not in ZENODO_MD5 or not z.endswith(".zip"):
            raise SystemExit(f"unknown archive {z!r}; choose from {sorted(k for k in ZENODO_MD5 if k.endswith('.zip'))}")

    dl = os.path.join(a.out, "downloads")
    os.makedirs(dl, exist_ok=True)

    log("1/4 key labels")
    labels_path = fetch(ZENODO.format(name="fma_keys_metadata.csv"),
                        os.path.join(dl, "fma_keys_metadata.csv"), ZENODO_MD5["fma_keys_metadata.csv"])
    labels = read_labels(labels_path)
    if a.dry_run:
        log("dry run: stopping before the large downloads")
        return

    log("2/4 FMA metadata (licences, durations)")
    meta = read_fma_tracks(fetch(FMA_METADATA_URL, os.path.join(dl, "fma_metadata.zip")))

    corpus = os.path.join(a.out, "corpus")
    audio = os.path.join(corpus, "audio")
    os.makedirs(audio, exist_ok=True)

    log("3/4 audio")
    kept, skipped = [], {"no label": 0, "licence": 0, "too short": 0, "no metadata": 0, "excluded": 0}
    for zname in a.zips:
        zpath = fetch(ZENODO.format(name=zname), os.path.join(dl, zname), ZENODO_MD5[zname])
        with zipfile.ZipFile(zpath) as z:
            members = {}
            for n in z.namelist():
                m = re.search(r"(\d+)\.(mp3|wav|flac|ogg|m4a)$", n, re.IGNORECASE)
                if m and not n.endswith("/"):
                    members[int(m.group(1))] = n
            log(f"  {zname}: {len(members)} audio members")
            for tid in sorted(members):
                if len(kept) >= a.tracks:
                    break
                if tid not in labels:
                    skipped["no label"] += 1; continue
                if tid in EXCLUDED_TRACKS:
                    log(f"  excluded {tid}: {EXCLUDED_TRACKS[tid]}")
                    skipped["excluded"] += 1; continue
                info = meta.get(tid)
                if info is None:
                    skipped["no metadata"] += 1; continue
                if not licence_ok(info["license"], a.allow_nc, a.allow_nd):
                    skipped["licence"] += 1; continue
                if info["duration"] < a.min_seconds:
                    skipped["too short"] += 1; continue
                ext = os.path.splitext(members[tid])[1].lower()
                dest = os.path.join(audio, f"{tid:06d}{ext}")
                with z.open(members[tid]) as src, open(dest, "wb") as out:   # explicit name: no path traversal
                    shutil.copyfileobj(src, out)
                kept.append((tid, os.path.relpath(dest, corpus), info))
    log(f"  kept {len(kept)}; skipped {skipped}")
    if not kept:
        raise SystemExit("no tracks passed the filters")

    log("4/4 manifest + attribution")
    tracks = []
    for tid, rel, info in kept:
        pc, minor = labels[tid]
        tracks.append({
            "file": rel,
            "label": f"FMA {tid}: {info['artist']} - {info['title']}",
            "sourceType": "real_music",
            "expectedKeyPitchClass": pc,
            "expectedKeyMinor": minor,
            "minimumDurationSeconds": a.min_seconds,
        })
    manifest = {
        "version": 1,
        "scope": "key",
        "minimumKeyAccuracy": a.min_accuracy,
        "minimumTracks": min(5, len(tracks)),
        "minimumMinutes": 20,
        "source": "FMAK key/mode labels (CC BY 4.0, doi:10.5281/zenodo.10719860) on FMA audio; "
                  "licence filter: " + ("NC allowed" if a.allow_nc else "no NC") + ", "
                  + ("ND allowed" if a.allow_nd else "no ND"),
        "tracks": tracks,
    }
    with open(os.path.join(corpus, "corpus.json"), "w") as f:
        json.dump(manifest, f, indent=2)
    with open(os.path.join(corpus, "ATTRIBUTION.txt"), "w") as f:
        f.write("Key labels: FMAK, S. Wong and G. Hernandez, CC BY 4.0, doi:10.5281/zenodo.10719860\n")
        f.write("Audio: Free Music Archive (Defferrard et al., github.com/mdeff/fma), licence per track below.\n\n")
        for tid, rel, info in kept:
            f.write(f"{rel}\t{info['artist']} - {info['title']}\t{info['license']}\tFMA track id {tid}\n")
    minutes = sum(i["duration"] for _, _, i in kept) / 60.0
    log(f"wrote {len(tracks)} tracks ({minutes:.0f} min) -> {os.path.join(corpus, 'corpus.json')}")
    log("next: build/stemdeck/StemDeckCorpusGate " + os.path.join(corpus, "corpus.json") + " report.json")


if __name__ == "__main__":
    main()
