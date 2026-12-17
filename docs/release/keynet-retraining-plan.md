# Plan: retrain the key model on music we may use

Written 2026-12-17. **Nothing has been downloaded or trained for shipping.** It needs the
owner's yes first (one download, below).

Why: today's `keynet.onnx` learned from shop previews and GTZAN, with no permission on
record ([MODEL-LICENCES.md](MODEL-LICENCES.md), item 4).

## Short answer

- **361 songs** can be used: their licences allow commercial use and do not ask us to share
  alike. They come from 61 artists. Size: **2.23 GB**, 21.4 hours.
- **Today's training recipe would fail on so few songs.** A smaller, better-shaped network
  did not, in a trial on numbers we already had.
- **The 30 test songs stay out, and so do their 5 artists.**
- If it is not clearly better than our own key analysis, we ship without a key model. That
  costs: 63.3% right instead of 80.0%, on those 30 songs.

## The songs

Full list, one line per song with artist, licence, key, zip and size:
[keynet-training-songs.csv](keynet-training-songs.csv). It was made from files already on
this Mac (FMAK labels, FMA metadata) plus the zips' own file lists.

| Step | Songs left |
|---|---|
| FMAK songs with a key label | 5,489 |
| Licence allows commercial use and changes | 538 |
| Minus the 5 test artists, all their songs | 507 |
| Minus songs under 30 seconds | 506 |
| Minus 7 marked "Sound Recording Common Law" (old recordings, rights unclear) | 499 |
| **Minus 138 "ShareAlike" songs** | **361** |

Why leave ShareAlike out: nobody has settled whether a model made from such songs must
carry the same licence. In the trial below, 499 songs were no better than 361, so they are
not worth the question. They are in the list, marked `SA`.

Of the 361, 335 ask for credit (CC BY) and 26 ask for nothing (24 CC0, 2 public domain).
The licence link recorded for every one was checked: none is non-commercial or "no
changes".

## What would be downloaded

| File | From | Size |
|---|---|---|
| 361 MP3 files, each read from inside 9 zips | [Zenodo 10719860](https://zenodo.org/records/10719860) | 2.23 GB |
| `fmakv2.csv`: the same labels with about 200 corrected | [Zenodo 12759100](https://zenodo.org/records/12759100) | 300 KB |

The zips are 37.5 GB together. Zenodo lets a program read only part of a file (tested), so
only the 361 songs are fetched. If that stops working, the zips can be fetched one at a
time, about 5 GB free needed for each.

Already here: the first labels, the song licences, PyTorch 2.8.0 and onnx 1.19.1. Nothing
to install. Each song is checked against the zip's own checksum.

Disk: 2.3 GB for the songs. Each is turned into WAV one at a time and the WAV deleted.

## Keeping the 30 test songs out

1. The test list is `validation/fmak/corpus/corpus.json`: 30 songs by Cloudkicker, Avaren,
   The Mind Orchestra, Gianluca Sgalambro and The First Class.
2. The fetch script drops those song ids **and every other song by those artists**, by
   artist id and by name. That removes 31 songs. No training song shares an album with a
   test song.
3. The training script checks this again and stops if one is found.
4. All settings are chosen on the training songs only, in 5 groups split **by artist**, so
   no artist is in both halves.
5. The 30 songs are graded once, at the end.

## How to train it

**The trial.** It used the 1,337 sets of numbers saved from the old training music. It is
only to choose a design: none of it would ship. Share of unseen songs with the exact key
right, average of 4 random splits:

| Training songs | Today's recipe | One small network used for all 12 keys |
|---|---|---|
| 361 | 31.6% | **61.0%** |
| 499 | 34.2% | 61.8% |
| 1,069 | 51.2% | 61.3% |

The new design asks the same question 12 times, "is this note the home note?", with the
same weights each time. So every song teaches all 12 keys. It takes the same 90 numbers in
and gives the same 24 out, so **the app needs no code change**. Script:
[evidence/keynet_small_data_check.py](evidence/keynet_small_data_check.py).

Limits of the trial: different music from FMAK, three sizes of network were tried, and
splits were by song, not by artist.

**Steps**

1. Fetch the 361 songs and `fmakv2.csv`. Write the credits file.
2. Turn each song into the 90 numbers with `SattariKeyDatasetEval`, the same code path the
   app uses.
3. Train. No single artist may count for more than 5%: Josh Woodward alone is 81 of the 361.
4. Choose the size in the 5 artist groups. Then train once on all 361.
5. Export `keynet.onnx`. Check that PyTorch and the app give the same answers.
6. Reset the confidence limit (now 0.45): a new model has its own scale.
7. Grade once on the 30 songs with `StemDeckCorpusGate`, shown / model alone / our analysis
   alone.

## When do we ship it

| | Needed | Today |
|---|---|---|
| Shown key, 30 test songs | 23 of 30 or better | 24 of 30 |
| Must beat our analysis alone | yes | 19 of 30 |
| Artist groups in training | better than our analysis alone | not known |

30 songs is few: one song is 3.3 points, and most are by two artists. So the artist groups
matter as much. GiantSteps and GTZAN can serve as an extra private test, never as training.

If it fails: `--models demucs,scnet,beat` (or whatever is decided for the others) leaves
the key model out.

## Time

| Part | Time |
|---|---|
| Download 2.23 GB | 3 minutes at 100 Mbit/s, 15 minutes at 20 Mbit/s |
| Songs to numbers, 21.4 hours of audio | not measured; timed on the first 10 songs |
| One training run | 1 to 2 seconds (measured, new design) |
| Grading the 30 songs | not measured here |

## Credits and what is still uncertain

- The label authors (Stella Wong, Gandalf Hernandez; CC BY 4.0) and every artist go in a
  credits file that ships with the app.
- The FMAK page says the dataset is meant for research. Its labels carry CC BY 4.0, which
  allows commercial use. I read the licence as the rule and the sentence as a description.
- The song licences are what the uploaders chose on FMA, as recorded in 2017. Nobody can
  fully prove an uploader had the rights. This is still far better footing than today.
- This is a reading, not legal advice.
