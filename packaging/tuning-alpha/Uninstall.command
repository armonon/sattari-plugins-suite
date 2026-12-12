#!/bin/sh
# Removes only what the Sattari tuning alpha installer added. Presets stay.
echo "This removes Sattari Auto Pitch and POLY from /Library. Your presets are kept."
echo "Quit your DAW first. Press Return to continue, or Control-C to cancel."
read -r _ || exit 1
sudo /bin/rm -rf \
  "/Library/Audio/Plug-Ins/Components/Sattari Auto Pitch.component" \
  "/Library/Audio/Plug-Ins/Components/POLY.component" \
  "/Library/Audio/Plug-Ins/VST3/Sattari Auto Pitch.vst3" \
  "/Library/Audio/Plug-Ins/VST3/POLY.vst3" \
  "/Library/Application Support/Sattari Audio/Tuning Alpha" || exit 1
for id in au vst3 support; do
  sudo /usr/sbin/pkgutil --forget "com.sattari.tuning-alpha.$id" >/dev/null 2>&1
done
/usr/bin/killall -9 AudioComponentRegistrar >/dev/null 2>&1
echo "Done. You can close this window."
