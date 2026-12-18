# Model and library licences: evidence table

Read on 2026-12-17. This is item 3 of [BEFORE-RELEASE.md](BEFORE-RELEASE.md).

**This is not legal advice.** It is a list of what the sources say, what our own
repo shows, and one reading of both. "Source says" and "my reading" are kept
apart. "Unknown" means it was looked for and not found, or not checked.

## Short answer

- **The code side is fine for a paid GPLv3 app.** You may charge for it, but you
  must offer the source, and buyers may pass copies on.
- **The models are the problem.** All four were trained at least partly on music
  that was not cleared for commercial use, or whose clearance we cannot show.
- **Worst: the Demucs stems model.** Its author says the weights are for research
  and that they cannot grant a licence.
- **Without Demucs and SCNet the app has no real stem separation.** The built-in
  quick split scores about 0 to 1 dB on 20 test songs; the models score 8.4 to 8.7.
- **Closed source is affordable on the library side** (JUCE and Rubber Band sell
  licences). It does nothing for the models.

## Blockers, ranked

| # | Blocker | Why it ranks here | Cheapest way out |
|---|---|---|---|
| 1 | **Demucs weights** (`neural-model.onnx`) | The author says no licence for commercial use, more than once | Leave it out of the build. Intel Macs and macOS 13 then have no neural stems |
| 2 | **SCNet weights** (Core ML) | The author says MIT, but the MUSDB18 maintainer says that dataset's limits reach commercial use of models trained on it | A lawyer's answer, or a replacement (see below) |
| 3 | **keynet** (`keynet.onnx`) | We trained it ourselves on shop previews and on GTZAN, with no permission on record | Turn it off today, or retrain on cleared music |
| 4 | **beat_this weights** (`beat-model.onnx`) | The authors say MIT, and also warn that some training files are restricted | A lawyer's answer, or turn it off |
| 5 | **App Store** (phone app) | Rubber Band says its GPL version may not go on Apple's stores | Buy Rubber Band and JUCE licences, or replace them |
| – | ~~Missing notices, and a wrong line in `LICENSING.md`~~ | Fixed 2026-12-17, not yet seen in a full release build | See "Fixed on 2026-12-17" |

Items 2, 3 and 4 share one open question: **do limits on training music carry over
to the trained model?** One lawyer's answer covers all three. Item 1 is different:
there the weights themselves have no commercial licence.

## The four models

SHA-256 is of the file in this folder. None of the four is tracked in git.

### 1. htdemucs, `models/neural-model.onnx`

| | |
|---|---|
| File | 370,159,002 bytes, `9a3e2d41…09ea7` |
| Where from | Our `tools/demucs_onnx/patch_and_export.py`, from `get_model("htdemucs")`. Upstream calls that checkpoint `955717e8`. The exact Demucs package version used is **unknown** |
| Code licence | MIT, Meta Platforms ([LICENSE](https://github.com/adefossez/demucs/blob/main/LICENSE)) |
| Weights, source says | 2022, the author: "The model weights are not covered by the MIT license" ([issue 327](https://github.com/facebookresearch/demucs/issues/327#issuecomment-1134828611)). 2023: weights are for research ([issue 508](https://github.com/facebookresearch/demucs/issues/508#issuecomment-1663033356)). Today the README says the weights' licence is not clear and that the author cannot grant one ([README, License](https://github.com/adefossez/demucs#license)) |
| Conflicting sign | The author's [Hugging Face copy](https://huggingface.co/adefossez/HTDemucs) was reported to carry an MIT tag in July 2026. When read today the card had **no** licence tag, and the [question about it](https://huggingface.co/adefossez/HTDemucs/discussions/1) showed no answer from the author |
| Trained on | MUSDB18-HQ plus 800 more songs ([README](https://github.com/adefossez/demucs)), described there as Meta's own data. Terms of those 800: **unknown** |
| Data terms | MUSDB18-HQ: educational use only, no commercial use without the rights holders ([Zenodo](https://zenodo.org/records/3338373)) |
| **My reading** | **Do not ship, sold or free, without a written licence from Meta.** The code licence does not cover the weights, and the one person who could explain says they cannot |

### 2. SCNet, `scnet_coreml.mlpackage`

| | |
|---|---|
| File | Zip of 34,543,230 bytes, `d15357c0…43c2f` |
| Where from | [demixr/scnet-executorch](https://github.com/demixr/scnet-executorch) v0.1.2, converted from the base checkpoint linked by [starrytong/SCNet](https://github.com/starrytong/SCNet) |
| Code licence | MIT for both. Both notices are in `plugins/stemdeck/native/Licenses/` |
| Weights, source says | The author, 2026-07-17: the released weights are under MIT, and converted copies may be passed on ([issue 35](https://github.com/starrytong/SCNet/issues/35#issuecomment-4999873539)) |
| Still unanswered there | Three later posts (22 Nov, 1 Dec, 3 Dec 2026) ask about paid apps and the training data. No reply when read |
| Trained on | "the MUSDB dataset" (its README) |
| Data terms | As above. Asked on 2026-10-08 whether the limits also cover commercial use of a trained model, a MUSDB18 project member answered that they do ([sigsep issue 87](https://github.com/sigsep/sigsep-mus-db/issues/87)). They pointed to the [track list](https://github.com/sigsep/website/blob/master/content/datasets/assets/tracklist.csv) for the rights holders |
| **My reading** | Much better than Demucs: there is a clear licence from the people who made the weights. But an author can only license their own rights, and the dataset's side says no. That member's answer is an opinion, not a court ruling. **Ask a lawyer before selling** |

### 3. beat_this, `models/beat-model.onnx`

| | |
|---|---|
| File | 87,575,309 bytes, `3b877d48…69c22` |
| Where from | Our `tools/beat_onnx/export_beat_audioin.py`, from the `final0` checkpoint of [CPJKU/beat_this](https://github.com/CPJKU/beat_this). Package version used: **unknown** |
| Code licence | MIT, JKU Linz |
| Weights, source says | Code and published weights are MIT. The same paragraph warns that some training files are copyrighted or under limited Creative Commons licences, and leaves it to the user to judge ([README, License](https://github.com/CPJKU/beat_this#license)) |
| Trained on | `final0` used every set except GTZAN. The [annotation list](https://github.com/CPJKU/beat_this_annotations) names asap, ballroom, beatles, candombe, filosax, groove_midi, guitarset, hainsworth, harmonix, hjdb, jaah, rwc, simac, smc and tapcorrect |
| Data terms | Beat labels: MIT repo. Audio is mixed: Groove MIDI is [CC BY 4.0](https://magenta.tensorflow.org/datasets/groove); RWC is [research use, by signed pledge](https://staff.aist.go.jp/m.goto/RWC-MDB/). The other sets: **not checked** one by one |
| **My reading** | Lowest risk of the four: clear MIT from a university, with an honest warning. The warning still leaves the judgement with us |

### 4. keynet, `models/keynet.onnx`

We trained this one, so there is nobody else to point to.

| | |
|---|---|
| File | 237,895 bytes, `9a1275e9…c617b`, dated 2026-08-01 |
| Code licence | Ours |
| Trained on | **GiantSteps Key (500 tracks) and GTZAN (837 tracks)** |
| How we know | (a) Commit `49d825d` says the model was retrained on the combined 1,337 tracks and re-exported. (b) `scripts/build_key_corpus.py` builds that set, and `scripts/train_keynet.py` does its final fit on all tracks. (c) Tested today: the older EDM-only model gets 35.6% of GTZAN right, this one 55.4%, which fits a model that learned from GTZAN. (d) Not proven: no log of the 1 August export was found |
| GiantSteps terms | The audio is previews from the Beatport shop ([README](https://github.com/GiantSteps/giantsteps-key-dataset/blob/master/README)), fetched by us from a university mirror. The repo gives no licence for audio or labels. A third-party tool lists CC BY-SA 4.0; my reading is that this cannot cover Beatport's recordings |
| GTZAN terms | No licence stated ([dataset page](https://huggingface.co/datasets/marsyas/gtzan): licensing field empty). A search excerpt of the [FMA paper](https://arxiv.org/abs/1612.01840) lists legality among its faults; the passage itself was not read. The key labels are MIT ([gtzan_key](https://github.com/alexanderlerch/gtzan_key)) |
| What is in the file | Weights learned from 90 summary numbers per track. No audio |
| **My reading** | The file almost certainly holds no recognisable music. But we copied commercial recordings to make it, with no permission on record. **Easiest to fix: retrain on cleared music** |
| Way out | [keynet-retraining-plan.md](keynet-retraining-plan.md): 361 songs whose licences allow commercial use |

**Tuned numbers, not models.** The tempo octave rule in `TrackAnalysis.cpp` was
tuned on GiantSteps Tempo, and the unused "Empirical" key profile was fitted on
GiantSteps Key. These are a few constants. I read them as low risk.

## What general sources say about training data

- **Creative Commons** says that in many cases a model is not a derivative of its
  training data, and that training may need no permission in some countries. Its
  cautious rule: with NonCommercial data, every stage up to sharing the model should
  be non-commercial. It says itself that this rule probably goes further than the law
  requires ([guidance](https://creativecommons.org/using-cc-licensed-works-for-ai-training-2/)).
- **My reading:** unsettled, and it differs by country.

## Libraries

| Part | Version | Licence | For a paid GPLv3 app |
|---|---|---|---|
| **JUCE** | 8.0.12 | **AGPLv3** or paid ([LICENSE.md](https://github.com/juce-framework/JUCE/blob/master/LICENSE.md), and our copy) | Fine. GPLv3 section 13 allows combining with AGPLv3 code |
| **Rubber Band** | 3.3.0 | GPLv2 or later, or paid ([licence page](https://breakfastquay.com/rubberband/license.html)) | Fine outside Apple's app stores |
| **Mixxx code** | `SoftTakeover.h`, 67 lines | The file says it was ported from Mixxx, which is GPLv2 or later ([LICENSE](https://github.com/mixxxdj/mixxx/blob/main/LICENSE)) | Fine. Notice added to the file and the bundle |
| ONNX Runtime | 1.22.0 | MIT, Microsoft | Fine. Its licence is in the bundle |
| VST3 SDK | the one inside JUCE | MIT (our copy) | Fine |
| Parts inside JUCE | with 8.0.12 | FLAC, Ogg Vorbis: BSD. AudioUnitSDK, SheenBidi: Apache 2.0. HarfBuzz: old MIT. libpng, zlib: zlib. JPEG: IJG | Fine. Their notices now ship |
| Parts inside Rubber Band | with 3.3.0 | KissFFT, Speex, Pommier: BSD-like, per its README | Fine. Notices now ship |
| SQLite, Core ML, Swift | part of macOS | System libraries | Fine |
| **SoundTouch** | – | – | **Not used.** No mention in our source, not in the built library |
| **Tracktion Engine** | in `third_party/` | GPLv3 or paid | **Not linked.** No engine code in the built library or link list |
| `demucs` command line | user installs it | MIT code, same weights as model 1 | Not shipped, but the app can run it. A paid feature built on it raises the same weights question |

## What makes the app GPLv3

1. **Rubber Band.** We hold no paid licence, so the app that contains it must be GPL.
2. **The Mixxx port.** I know of no paid licence for Mixxx code (not searched further).
3. **JUCE.** We hold no paid licence, so AGPLv3 applies to it. That also asks for the
   source, and adds a duty for programs people use over a network. This app has no
   such service.

In practice: sell it at any price, give every buyer the exact source and build
scripts, add no "you may not copy" rule, and accept that buyers may share it.

**Weights and the GPL: open question.** If a model counts as part of the program,
a "no commercial use" rule on it clashes with the GPL, which forbids extra limits. If it
counts as separate data shipped alongside, it does not. I found no settled answer.

## What closed source would take

| Need | Cost, read today | Note |
|---|---|---|
| JUCE licence, per developer | **Free** up to $20,000 revenue a year. **$40 a month or $800 once** up to $300,000. **$175 a month or $3,500 once** above that ([prices](https://juce.com/get-juce/)) | For a company, all its revenue counts, not only this app's ([JUCE 8 terms](https://juce.com/legal/juce-8-licence/)). The shop now sells JUCE 9 licences, which it says cover older versions |
| Rubber Band licence, one payment | **£590** with a prominent credit. **£1,490** without credit, under 10 staff. **£9,320** for 10 or more. VAT extra ([prices](https://breakfastquay.com/technology/license.html)) | Or replace it with [Signalsmith Stretch](https://github.com/Signalsmith-Audio/signalsmith-stretch) (MIT): no fee, but the sound and timing work starts over |
| Mixxx port | Our time | Rewrite `SoftTakeover.h` (67 lines) from a plain description, not from the old file |
| Source already public | Cannot be undone | Anyone who has the GPL version keeps it |
| Our own code | – | Git shows two author names. Confirm that both are the owner |

Lowest cash cost: **£590 plus VAT** while revenue is under $20,000, with the Mixxx
rewrite. **The models are a separate cost.**

## Replacement options

| Option | Cost | Gains | Costs or risks |
|---|---|---|---|
| **Stems: leave Demucs out, keep SCNet** | Free | Removes blocker 1; 370 MB smaller per copy | Apple silicon on macOS 14+ only. Blocker 2 stays |
| **Stems: Spleeter** (Deezer) | Free, plus converting and testing | Its paper says the models are MIT and [not trained on MUSDB18](https://github.com/deezer/spleeter/blob/master/paper.md) | The README states MIT for the code only. Deezer's training data is not public. An older design; quality here **not measured**, expect less |
| **Stems: paid SDK** ([LALAL.AI](https://www.lalal.ai/local-processing-sdk/), [AudioShake](https://audioshake.ai/sdk)) | Price on request only | A contract instead of a guess | **Cannot simply be linked into a GPL app**: needs the closed-source route first. Ask what their training data was |
| **Stems: train our own** | Unknown, the largest | Clean if the music is. [Slakh2100](https://zenodo.org/records/4599666) is CC BY 4.0 | Slakh is synthetic and, as far as I know, has no vocals. Needs licensed multitracks, a GPU budget and months |
| **Stems: licences for MUSDB18** | Unknown | Keeps SCNet | Many separate rights holders. Not realistic |
| **Beats: turn the model off** | Free | Removes blocker 4 | Right tempo on our 657 test tracks falls from 87.7% to 80.4% |
| **Beats: other open models** | – | – | madmom's models are [non-commercial](https://github.com/CPJKU/madmom#license). BeatNet's repo is CC BY 4.0; its training data was not checked |
| **Key: turn the model off** | Free | Removes blocker 3 today | Exact key on our 30 real songs falls from 80.0% to 63.3% |
| **Key: retrain on FMAK** | Our time, plus a download to approve | Labels are [CC BY 4.0](https://zenodo.org/records/12759100), and `scripts/fetch_fmak_corpus.py` already keeps only songs whose licence allows commercial use | Keep our 30 test songs out of training. Artists must be credited. Accuracy unknown until tried |

**Downloading a model on first run does not fix a licence.** It makes the installer
smaller and lets us withdraw a model later, but we would still be supplying it. If
users fetch it from its author we no longer copy it, but a paid feature that depends on
it is still commercial use.

## What I would do

1. **Take Demucs out of the release.**
2. **Retrain keynet on cleared music**, or ship with it off.
3. **Put one question to a lawyer:** may a paid app ship weights that their authors
   licensed as MIT, when part of the training music was not cleared for commercial
   use? That settles SCNet and beat_this.
4. **Meanwhile test Spleeter** on the same 20 songs, so there is a fallback if the
   answer is no.
5. **Stay GPLv3** for the Mac release. Buy licences only for the App Store, a paid
   stems SDK, or a closed product.

Selling without step 3 is a risk only the owner can accept.

## The four release choices

The app works with each one, and one option on the release script makes it:
`scripts/release_stemdeck.sh --choice a` (or b, c, d). Without the option, all four models
go in. Which to use is the owner's decision.

| Choice | Models inside | Open licence questions left | Installer, Apple-silicon-only test build |
|---|---|---|---|
| **a** | all four | Demucs (its author says no commercial licence), SCNet, keynet, beat_this | 952 MB |
| **b** | no Demucs | SCNet, keynet, beat_this | 437 MB |
| **c** | no Demucs, no keynet | SCNet, beat_this: one lawyer's answer covers both | 437 MB |
| **d** | none | none about models | 95 MB |

"Uncleared" in **d** means: any model whose licence or training music is in doubt. Today that
is all four. A key model [retrained on cleared songs](keynet-retraining-plan.md) could
join choice d (`--models key`).

**What the user loses, next to a:**

| | a | b | c | d |
|---|---|---|---|---|
| **Stems**, Apple silicon with macOS 14 or later | AI, 8.7 dB | same as a | same as a | quick stems, 1.0 dB |
| **Stems**, Intel or macOS 13 | AI, 8.4 dB, slow | **quick stems, 1.0 dB** | quick stems, 1.0 dB | quick stems, 1.0 dB |
| **Tempo** right, 657 EDM previews | 87.7% | 87.7% | 87.7% | **80.4%** |
| **Key** exactly right, 30 songs | 80.0% | 80.0% | **63.3%** | 63.3% |

Stems are the average score over 20 test songs, higher is better. Quick stems are a
rough split: a cut vocal stays partly audible, and bass is about 7 dB too loud. Everything else
(mixing, Arrange, export) is the same in all four.

In **d**, also: with the "Keep tracks in time" default, beats come from the basic analysis,
and tracks are stretched to a straight grid instead of following their own beats. The
timing figures in our reports were made with the beat model, so they do not cover d.

**What the app says on screen**

| Where | Words |
|---|---|
| A channel, All tools | b or c on Intel or macOS 13: "AI stems need an Apple silicon Mac with macOS 14 or later." In d: "This copy has no AI stems." Both add that switches use the quick stems. "Get stems" is greyed out |
| The channel on the board | "quick stems" |
| Tools, bottom line | c: "Key comes from the basic analysis: the AI model is not in this copy." d: the same for tempo, beats and key |
| Installer and Read Me | Which models are inside, and what that means |

For other mixes use `--models`, with any of `demucs`, `scnet`, `beat`, `key`, or `none`.
The script stops if a left-out model turns up in a bundle anyway.

One limit: the app also looks in the user's own Library folder for models, and for a
`demucs` command the user installed. Someone who has those still gets those stems. We
would not be shipping them.

## Past public releases: none of the four models

Checked on 2026-12-17, changing nothing. The public repo has four releases: Auto Pitch
0.1.4, and three Vocal Engine test builds. There has never been a public Songboard
release. Their file lists hold none of the four models, and no branch, tag or commit in
the repo does either. Not proven: whether a model is embedded inside the 0.1.4 program
file itself; its build files show no sign of one.

A fifth model is public: `plugins/auto-pitch/models/crepe.onnx` (pitch tracking, 1.95 MB)
is in the source of Auto Pitch. It is not part of Songboard, and its licence was not
checked.

## Fixed on 2026-12-17

- `LICENSING.md` now says JUCE 8 is AGPLv3 or paid, and that a closed-source version needs
  `SoftTakeover.h` rewritten.
- All licence texts go into every bundle, in `Contents/Resources/Licenses`. The list is
  `packaging/songboard/notices.txt`. `release_stemdeck.sh` stops if a text is missing,
  differs from its source, or if JUCE or Rubber Band brings a licence file the list does
  not know.
- The Mixxx notice is in `SoftTakeover.h`, and `SattariKeyNet.h` names the real training
  music.

## Limits of this check

- gnu.org did not answer. GPL points come from our own `LICENSE` file and a search
  summary of the GNU pages.
- Zenodo pages block scripts; those records were read through Zenodo's own API.
- Web pages can change. Prices and answers are as read on 2026-12-17.
- Nobody was contacted and no model or dataset was downloaded.
- The search for GPL code covered comments that name their source. Copied code with
  no such comment would not show up.
- Not checked: patents, trademarks, rights in the music users load, and the Windows
  build.
