# Downloadable Installers (Windows + macOS)

The `Release Installers` GitHub workflow (`.github/workflows/release-installers.yml`)
builds, qualifies and packages the consolidated suite into:

| Platform | File | Installs |
|---|---|---|
| Windows 10/11 x64 | `Sattari-Audio-<version>-windows-x64-setup.exe` | VST3 → `C:\Program Files\Common Files\VST3`, standalone apps → `C:\Program Files\Sattari Audio`, Start menu entries, uninstaller, Microsoft VC++ runtime |
| macOS 13.3+ (universal) | `Sattari-Audio-<version>-macos.pkg` | AU → `/Library/Audio/Plug-Ins/Components`, VST3 → `/Library/Audio/Plug-Ins/VST3`, apps → `/Applications/Sattari Audio` (each format optional) |

Both installers include the licenses, third-party notices and a `SOURCE.txt` that
points to the exact source revision (open-source distribution, owner decision
2026-12-07). Uninstall never removes user presets or settings.

Installers are built only from a qualified candidate archive
(`scripts/qualify_suite.py`). `scripts/build_installers.py` re-checks every file
against that archive's manifest before packaging. Nothing is rebuilt in between.

## Running it

GitHub → Actions → **Release Installers** → *Run workflow*, enter a version such as
`0.1.0-beta.1`, and tick *draft release* to attach the installers to a **draft**
pre-release. Pushing a `v*` tag does the same. Publishing the draft is a manual
decision after the gates in [launch-readiness.md](launch-readiness.md).

With no signing secrets configured, the workflow still produces installers named
`...-unsigned`. Windows SmartScreen and macOS Gatekeeper will warn on those.

## One-time signing setup (owner)

Add these under GitHub → Settings → Secrets and variables → Actions. Never paste
them into chat or commit them.

**Windows: Azure Artifact Signing**
1. Create an Artifact Signing account and a *Public Trust* certificate profile
   (identity validation required), and note the region endpoint, e.g.
   `https://eus.codesigning.azure.net/`.
2. Create an app registration (service principal) with the
   *Artifact Signing Certificate Profile Signer* role on that profile.
3. Secrets: `AZURE_TENANT_ID`, `AZURE_CLIENT_ID`, `AZURE_CLIENT_SECRET`.
   Variables: `AZURE_SIGNING_ENDPOINT`, `AZURE_SIGNING_ACCOUNT`, `AZURE_CERT_PROFILE`.

**macOS: Developer ID and notarization**
1. Export the *Developer ID Application* and *Developer ID Installer* certificates
   (with private keys) from Keychain Access as `.p12` files with one password.
2. Create an App Store Connect API key (Users and Access → Integrations → Keys),
   download the `.p8`, and note its Key ID and Issuer ID.
3. Secrets: `MACOS_APP_CERT_P12` and `MACOS_INSTALLER_CERT_P12` (`base64 -i file.p12`),
   `MACOS_CERT_PASSWORD`, `NOTARY_KEY_P8` (`base64 -i AuthKey_XXXX.p8`),
   `NOTARY_KEY_ID`, `NOTARY_ISSUER`.
   Variables: `MACOS_APP_IDENTITY` (e.g. `Developer ID Application: Name (TEAMID)`),
   `MACOS_INSTALLER_IDENTITY` (`Developer ID Installer: Name (TEAMID)`).

## Local builds

```sh
# macOS, from a qualified archive (add --installer-identity / --notary-profile to sign)
python3 scripts/build_installers.py macos --archive build/packages/Sattari-Suite-macos-universal-X.zip \
  --output build/installers --version 0.1.0

# Windows (Inno Setup 6 installed)
python scripts/build_installers.py stage-windows --archive build\packages\Sattari-Suite-windows-x64-X.zip --out build\win-stage --version 0.1.0
python scripts/build_installers.py compile-windows --stage build\win-stage --output build\installers --vc-redist vc_redist.x64.exe
```

## Still required before public release

A successful build is not acceptance. Before publishing, test a clean install,
update and uninstall on real Windows 10/11 and macOS machines, then scan and use
the plug-ins in the named DAWs.
