#!/bin/zsh
# Usage: check_bundles.sh STATE. Records every exact-bundle check; keeps going on failure.
S=$1; B=$S/bundles; T=build/tools; fails=0
rec() { local label=$1 art=$2 arch=$3; shift 3
  python3 scripts/freeze_tuning_candidate.py record --state $S --label $label --artifact "$art" --execution-architecture $arch -- "$@" | sed 's/;.*//' ; [[ ${pipestatus[1]} == 0 ]] || fails=$((fails+1)); }
for arch in arm64 x86_64; do for p in "auto-pitch:Sattari Auto Pitch:Ap01" "poly:POLY:Poly"; do
  id=${p%%:*}; rest=${p#*:}; name=${rest%%:*}; code=${rest#*:}; au="$PWD/$B/AU/$name.component"; v3="$PWD/$B/VST3/$name.vst3"
  rec wrapper-$id-au-$arch "$au" $arch /usr/bin/arch -$arch $T/wrapper_midi_probe "$au" $code
  rec wrapper-$id-vst3-$arch "$v3" $arch /usr/bin/arch -$arch $T/wrapper_midi_probe "$v3"
  rec timeline-$id-au-$arch "$au" $arch python3 tools/alpha-checks/timeline.py au $T/au_timeline_probe "$au" $arch
  rec timeline-$id-vst3-$arch "$v3" $arch python3 tools/alpha-checks/timeline.py vst3 $T/vst3_timeline_probe "$v3" $arch
  rec pluginval10-$id-vst3-$arch "$v3" $arch /usr/bin/arch -$arch /Applications/pluginval.app/Contents/MacOS/pluginval --validate-in-process --strictness-level 10 --timeout-ms 300000 --validate "$v3"
done; done
H=build/host-matrix/SattariHostMatrix_artefacts/Release/SattariHostMatrix
for p in "auto-pitch:Sattari Auto Pitch" "poly:POLY"; do id=${p%%:*}; name=${p#*:}
  rec hosts-$id-au "$PWD/$B/AU/$name.component" arm64 $H "$PWD/$B/AU/$name.component" --report $S/checks/hosts-$id-au.report.txt
  rec hosts-$id-vst3 "$PWD/$B/VST3/$name.vst3" arm64 $H "$PWD/$B/VST3/$name.vst3" --report $S/checks/hosts-$id-vst3.report.txt
done
echo "failures: $fails"; exit $((fails>0))
