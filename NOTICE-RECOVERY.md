# Isolated Sattari notice-recovery candidate

This is a source-only test copy of the complete restored Sattari suite, not a replacement project or a plugin release. Original files and candidates are unchanged. The copy preserves 912 source inputs by SHA-256; its initial local Git commit follows existing ignore rules and is not a claim to include all ignored inputs.

Changes: recover 15 missing dependency notices and two further ONNX notices from exact archived package/source hashes; defer Python annotation evaluation in the release-contract runner so it imports under this Mac's system Python 3.9 as well as installed Python 3.15.

Validation: the 12-case suite qualification test changes from one missing-notice failure to all passing. The four candidate-package tests, two installer source/notice guards, and nine release-runner tests pass (27 distinct checks). The nine runner tests also pass on Python 3.15. Before the compatibility change, Python 3.9 fails at import while Python 3.15 passes; original failure logs are retained outside this copy in `../evidence/phase2-notices/`.

See `docs/release-evidence/notice-recovery-2026-10-24/` for exact provenance and independent review. Dependency source completeness, the owner's licensing arrangement, exact final artifact qualification, signing/notarization, named-host workflows and installation remain open. No plugin binary, seal, license choice, installed bundle or user session was changed.

Rollback is to keep using the original restored sources/candidates. The local recovery commit can be reviewed or reverted independently. No cleanup is authorized.
