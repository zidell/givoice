# Releasing

Android has a [Google Play release plan](android-play-release.md) and a
[Korean store listing draft](android-play-listing.ko.md). The desktop workflows
do not build or publish Android.

Desktop releases are automatic. When a push to `main` passes CI, `auto-release.yml` checks
each platform for changes since its last tag, raises the patch version by one, tags the
tested commit and starts that platform's release workflow. A push that changes only
documentation releases nothing, and `[skip release]` in the commit message skips a
release on purpose.

| Platform | Release when these change |
| --- | --- |
| macOS | `native/macos`, `packaging/macos-entitlements.plist` |
| Ubuntu | `native/linux`, `native/shared/updater`, `native/shared/realtime`, `packaging/build-deb.sh` |
| Windows | `native/windows`, `native/shared/updater`, `native/shared/realtime` |

`native/shared/audio`, `assets`, `docs/readme.txt` and `config.toml.example` count for every platform. To ship
a minor or major version, push the tag by hand (for example `macos-v0.2.0`); automatic
releases continue from the highest tag.

Each platform ships from its own tag series:

| Platform | Tag | Workflow | Release files | How installed apps update |
| --- | --- | --- | --- | --- |
| macOS | `macos-vX.Y.Z` | `native-macos-release.yml` | `Givoice-macos-arm64.dmg`, `Givoice-macos-x64.dmg` (signed, notarized) | Sparkle reads `appcast-<arch>.xml` from the landing page and installs the downloaded update on quit |
| Ubuntu | `linux-vX.Y.Z` | `native-linux-release.yml` | `Givoice-ubuntu-amd64.deb`, `Givoice-ubuntu-amd64`, `SHA256SUMS` | The installed binary launches the verified per-user executable |
| Windows | `windows-vX.Y.Z` | `native-windows-release.yml` | `Givoice-windows-x64.exe` (portable, unsigned), `SHA256SUMS` | The original portable EXE launches the verified per-user executable |

Release file names carry no version, so the landing page links straight to the files of
each platform's newest tag (`releases/download/<tag>/<file>`). GitHub's
`releases/latest/download/` cannot serve three tag series at once, so the page is
re-rendered instead: every release workflow redeploys it when it finishes, and the
download links, `appcast-*.xml` and `linux-version.txt` follow the newest tag. Until the
first `windows-v*` tag exists the page leaves the Windows download out. Tags created by
the workflow token do not trigger workflows on their own, so `auto-release.yml`
dispatches the release workflow itself.

The Windows EXE is not code-signed, so Windows SmartScreen warns on first launch
(More info → Run anyway); the landing page says so.

## Background updates

Versioned builds download updates without interrupting a recording. macOS uses
Sparkle signatures and the install-on-quit handler. The tray restart action lets
Sparkle finish replacing the bundle before relaunching.

Windows x64 and Ubuntu amd64 check after 10 seconds and every six hours.
`scripts/render_site.sh` publishes `windows-update.txt` and `linux-update.txt`
with the numeric version, byte count and GitHub asset SHA-256. These platforms
trust GitHub Pages over HTTPS for the digest and use fixed GitHub release URLs.
The digest checks file integrity. It is not a separate publisher signature.
The updater verifies the bytes before publishing a version directory and again
before launching it. A version probe checks the runtime before switching. The
original launcher remains the login and restart target. If a download, hash
check, probe or launch fails, the previous executable remains available.

The caches live under `%LOCALAPPDATA%/givoice/updates/windows` and
`$XDG_DATA_HOME/givoice/updates/linux` (default `~/.local/share` data home).
Linux keeps the DEB's private AT-SPI libraries. Ship a new base package for
changes to those libraries or system integration. Users of older Windows and
Ubuntu releases need to upgrade once manually. Unversioned builds skip updates.

## Local macOS rebuilds

For the first signed local build, set `GIVOICE_CODESIGN_IDENTITY` to the existing
Developer ID Application identity in the login keychain and run
`bash native/macos/build.sh`. Later builds reuse that installed app's signing
identity when its valid certificate is available; they fail instead of replacing
it with an ad-hoc build if the certificate is missing. An explicitly supplied
identity still takes precedence, including in CI.

Ad-hoc signatures identify a particular binary hash, so rebuilding can leave
Privacy & Security showing an enabled entry while the new executable is denied.
After switching from an ad-hoc build to Developer ID signing, reauthorize the
Givoice entry once and relaunch. Keeping the same signed identity preserves the
app's designated requirement across subsequent builds.

## Secrets

Repository secrets (values never go in the repository):

- macOS signing and notarization: `GIVOICE_MAC_CERTIFICATE_BASE64`,
  `GIVOICE_MAC_CERTIFICATE_PASSWORD`, `GIVOICE_MAC_SIGNING_IDENTITY`,
  `GIVOICE_APPLE_ID`, `GIVOICE_APPLE_APP_PASSWORD`, `GIVOICE_APPLE_TEAM_ID`.
- Sparkle update signing: `GIVOICE_SPARKLE_PRIVATE_KEY`. Its public half is
  `SUPublicEDKey` in `native/macos/Info.plist`. The maintainer's login keychain holds
  the original under the `givoice` account (`generate_keys --account givoice`).
  **If this key is lost, installed macOS apps can no longer accept updates**, so keep
  an offline backup (`generate_keys --account givoice -x <file>`).
