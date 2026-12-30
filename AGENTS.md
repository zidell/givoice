# Givoice

## Commit, push and deploy after every change

After local verification, **immediately commit your own changes, push to `main` and complete deployment without waiting for another request or confirmation**. This repository rule overrides the global push-on-request default.
If the remote is ahead, run `git pull --rebase` and retry. Never force push.
Verify the remote commit and follow the applicable CI and deployment workflows through completion.
Check Pages and Auto release after CI, then verify the published GitHub Release for each affected platform.

## Development branch

Work directly on `main` by default. Do not create a feature or fix branch unless
the user explicitly requests one. Changes are infrequent, and pushing tested
changes to `main` lets the existing CI and automatic release workflow ship them.

For requests to change an installed app's preferences, read
[docs/agent-settings.md](docs/agent-settings.md) first. It describes the actual
per-user files, platform-specific keys, syntax, and how to apply changes.
Do not edit `config.toml.example` to change a user's installed app settings.

When changing settings code, keep that guide and the generated configuration
comments consistent with the platform loaders and defaults.

For reusable cross-platform design principles and blind-agent test results, see
[Agent Configuration Accessibility](https://github.com/zidell/agent-configuration-accessibility).

Release tags, fixed release file names, signing secrets and update feeds are
described in [docs/releasing.md](docs/releasing.md).

## Maintainer's development builds

On the maintainer's Windows, macOS and Linux machines, build affected apps
from source and run the development build for immediate verification before
publishing. Never substitute a release download. Check recording state before
restarting, preserve local edits, and verify the running executable and startup
path. A successful GitHub release does not update these development builds.

On Windows, build with `native/windows/build.ps1` without setting
`GIVOICE_VERSION`. If the active checkout contains unrelated edits, use a clean
worktree at the intended revision. Back up the old executable and update the
maintainer's existing `dist-native/Givoice.exe` and companion readme. Restart
in the interactive user session and verify the running file matches the build.

## Maintainer's local macOS dev loop

Check whether the Mac has the local watcher. If absent, build with
`bash native/macos/build.sh` and reopen `dist-native/Givoice.app` when idle.
On machines with the watcher, the maintainer runs this build as a login
LaunchAgent and rebuilds it automatically on source changes. Those scripts are
personal and live only in the gitignored `local/` directory, so a fresh clone
does not have them. When moving to another machine, copy `local/` along and run
`bash local/install_macos_login_app.sh` once. The app's only dependency on this
setup is the `GIVOICE_KEEPALIVE=1` relaunch check in
`native/macos/Sources/Givoice/main.swift`.

## Local Linux verification

After changing Linux app behavior or UI, build and test with
`python3 native/linux/run.py --build`, which builds/tests, installs, and restarts
the locally installed app through a transient user systemd service so the
maintainer can immediately verify the change. Check whether recording is active
before restarting; do not discard an active recording. Report what was actually
verified and any remaining limits. Source edits alone do not complete a local
app change.

For start/restart without rebuilding, use `python3 native/linux/run.py` or
`python3 native/linux/run.py --restart`. Never launch the long-running app
directly with an agent exec tool, shell backgrounding/nohup, or a detached
subprocess: the agent may still own and clean up its process group/cgroup.
Verify the app belongs to its own user systemd service. Build-only/test/package
commands must not restart it. These transient services do not enable login startup.
