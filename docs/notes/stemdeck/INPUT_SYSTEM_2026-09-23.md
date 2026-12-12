# Desktop input upgrade — 2026-09-23

Implemented record arm independent of monitoring, safe monitor-off defaults, multichannel input layouts up to 32 inputs, a complete enabled-channel menu with device-settings access, explicit standalone input-mute gate release on arm/monitor, low-latency input FX/PDC bypass, held clip status, missing-channel silence, and persisted input settings with monitor-off restore.

The low-latency switch bypasses input EQ/filter, input insert processing and channel compensation. Master processing and physical driver latency remain. Disarming silences the individual channel recording without shortening its timeline; the global raw mic safety reference remains separate.

Fresh `StemDeckChannelIdentity` and `StemDeckRtSafety` contracts pass. Tests include channel 8 through the actual processor, a 512-sample compensation bypass, unavailable-channel fail-silence, monitor-off reconnect and state restore. Standalone app rebuilt and bundle/model/helper/signature checks pass. A 1280×800 offline UI render was inspected.

Physical round-trip latency and real interface unplug/replug are not signed off. No USB interface was listed in the current device inventory. No physical microphone capture or speaker test signal was used. A browser physical-loopback probe and full cross-version report are in `/Users/lillypad/Downloads/sattari-custom-site/site/INPUT_SYSTEM_2026-09-23.md`.

Not installed, deployed, committed or pushed.
