#!/usr/bin/env python3
"""Fetch part of the MUSDB18-HQ TEST set without downloading the 22.7 GB zip.

Source: https://zenodo.org/records/3338373 (musdb18hq.zip, 22,656,664,047 bytes,
md5 12d4f2ecd55245a4688754dd76363103). Licence: non-commercial research only
(Zenodo "other-nc"; see https://sigsep.github.io/datasets/musdb.html). The audio
is for internal grading of StemDeck's separators. Never commit or ship it.

How: Zenodo serves byte ranges, so this reads the zip's central directory, picks
the test/ entries of the first N test tracks (sorted by name), and fetches and
inflates only those, checking every file's CRC-32 against the directory.

Run it isolated, since it handles downloaded data:
    python3 -I scripts/fetch_musdb18hq_test.py validation/separation/musdb18hq-test 20

Writes <dest>/<track>/{mixture,drums,bass,other,vocals}.wav and <dest>/MANIFEST.txt.
Optional third argument i/n fetches only every n-th track from i (run n at once).
Resumable: a file that already exists with the right size and CRC is skipped.
"""
import os
import struct
import sys
import time
import urllib.request
import zlib

URL = "https://zenodo.org/api/records/3338373/files/musdb18hq.zip/content"
SIZE = 22656664047
STEMS = ("mixture", "drums", "bass", "other", "vocals")


def fetch_range(start, end, tries=5):
    for attempt in range(tries):
        try:
            req = urllib.request.Request(URL, headers={"Range": f"bytes={start}-{end}",
                                                       "User-Agent": "stemdeck-eval"})
            with urllib.request.urlopen(req, timeout=300) as r:
                if r.status != 206:
                    raise RuntimeError(f"expected 206, got {r.status}")
                data = r.read()
            if len(data) != end - start + 1:
                raise RuntimeError("short read")
            return data
        except Exception as error:  # network hiccup: back off and retry
            if attempt == tries - 1:
                raise
            print(f"  retry {attempt + 1}: {error}", flush=True)
            time.sleep(5 * (attempt + 1))


def central_directory():
    tail = fetch_range(SIZE - 65536, SIZE - 1)
    i = tail.rfind(b"PK\x05\x06")
    if i < 0:
        raise RuntimeError("no end-of-central-directory record")
    cd_size, cd_off = struct.unpack("<II", tail[i + 12:i + 20])
    j = tail.rfind(b"PK\x06\x06")
    if j >= 0:
        cd_size, cd_off = struct.unpack("<QQ", tail[j + 40:j + 56])
    cd = fetch_range(cd_off, cd_off + cd_size - 1)
    entries, p = [], 0
    while p < len(cd) and cd[p:p + 4] == b"PK\x01\x02":
        method, = struct.unpack("<H", cd[p + 10:p + 12])
        crc, csz, usz = struct.unpack("<III", cd[p + 16:p + 28])
        nl, el, cl = struct.unpack("<HHH", cd[p + 28:p + 34])
        off, = struct.unpack("<I", cd[p + 42:p + 46])
        name = cd[p + 46:p + 46 + nl].decode("utf-8")
        extra = cd[p + 46 + nl:p + 46 + nl + el]
        q = 0
        while q + 4 <= len(extra):
            hid, hl = struct.unpack("<HH", extra[q:q + 4])
            d, k = extra[q + 4:q + 4 + hl], 0
            if hid == 1:  # zip64 sizes / offset, present only for saturated fields
                if usz == 0xFFFFFFFF: usz, = struct.unpack("<Q", d[k:k + 8]); k += 8
                if csz == 0xFFFFFFFF: csz, = struct.unpack("<Q", d[k:k + 8]); k += 8
                if off == 0xFFFFFFFF: off, = struct.unpack("<Q", d[k:k + 8]); k += 8
            q += 4 + hl
        entries.append(dict(name=name, method=method, crc=crc, csize=csz, usize=usz, offset=off))
        p += 46 + nl + el + cl
    return entries


def crc_of(path):
    crc = 0
    with open(path, "rb") as f:
        while chunk := f.read(1 << 22):
            crc = zlib.crc32(chunk, crc)
    return crc & 0xFFFFFFFF


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    dest, count = os.path.abspath(sys.argv[1]), int(sys.argv[2])
    shard, shards = (int(x) for x in (sys.argv[3] if len(sys.argv) == 4 else "0/1").split("/"))
    entries = central_directory()
    tracks = sorted({e["name"].split("/")[1] for e in entries
                     if e["name"].startswith("test/") and e["name"].count("/") == 2 and e["name"].endswith(".wav")})
    print(f"{len(tracks)} test tracks in the archive; taking the first {count} by name", flush=True)
    chosen = tracks[:count]
    os.makedirs(dest, exist_ok=True)
    manifest = []
    for n, track in enumerate(chosen, 1):
        if (n - 1) % shards != shard:
            continue
        if "/" in track or track.startswith(".") or ".." in track:
            raise RuntimeError(f"unsafe track name {track!r}")
        folder = os.path.join(dest, track)
        os.makedirs(folder, exist_ok=True)
        for stem in STEMS:
            entry = next(e for e in entries if e["name"] == f"test/{track}/{stem}.wav")
            out = os.path.join(folder, f"{stem}.wav")
            if os.path.exists(out) and os.path.getsize(out) == entry["usize"] and crc_of(out) == entry["crc"]:
                manifest.append((track, stem, entry["usize"], entry["crc"]))
                continue
            header = fetch_range(entry["offset"], entry["offset"] + 29)
            if header[:4] != b"PK\x03\x04":
                raise RuntimeError(f"bad local header for {entry['name']}")
            nl, el = struct.unpack("<HH", header[26:30])
            start = entry["offset"] + 30 + nl + el
            raw = fetch_range(start, start + entry["csize"] - 1)
            if entry["method"] == 8:
                data = zlib.decompressobj(-15).decompress(raw)
            elif entry["method"] == 0:
                data = raw
            else:
                raise RuntimeError(f"unsupported zip method {entry['method']}")
            if len(data) != entry["usize"] or (zlib.crc32(data) & 0xFFFFFFFF) != entry["crc"]:
                raise RuntimeError(f"CRC/size mismatch for {entry['name']}")
            tmp = f"{out}.{os.getpid()}.part"
            with open(tmp, "wb") as f:
                f.write(data)
            os.replace(tmp, out)
            manifest.append((track, stem, entry["usize"], entry["crc"]))
        print(f"[{n}/{len(chosen)}] {track}", flush=True)
    if shards > 1:  # the manifest is written by a final unsharded (all-skip) pass
        print("shard done", flush=True)
        return
    with open(os.path.join(dest, "MANIFEST.txt"), "w") as f:
        f.write("# MUSDB18-HQ test subset, from zenodo.org/records/3338373 (non-commercial research licence)\n")
        f.write("# track\tstem\tbytes\tcrc32\n")
        for track, stem, size, crc in manifest:
            f.write(f"{track}\t{stem}\t{size}\t{crc:08x}\n")
    print("done", flush=True)


if __name__ == "__main__":
    main()
