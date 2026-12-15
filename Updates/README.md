# Software Updates on DJI Goggles 3

The signed GhostGates Core companions provide a temporary Software Updates menu on the tested Goggles 3 build 38460. The wireless package updates the goggles copy of Core. The phone and PC apps, menu tools and DJI firmware are separate. No boot changes or periodic online checks are made.

## On the goggles

1. Leave the aircraft disconnected and exit AR. Connect the goggles to a signed Core companion using its normal USB connection.
2. Choose **Software Updates** in the Android menu or Windows Sync tab. This installs the bundled Core baseline when needed, preserves newer Core versions and starts the menu session. Core and the other edition use the same goggles folder. Switching editions replaces the application files.
3. In the goggles open **… → Wi-Fi** and save a network if needed. **Connect on demand** leaves the network disconnected between requests.
4. Open **… → Software Updates → Check for Updates**. Only a newer version offers **Install Update**. Confirm **Download and Install** and keep power connected. The check and download request Wi-Fi separately. Installation runs offline.
5. After installation, leave the panel before starting AR from the Core companion. The next launch uses the installed version. After starting AR or rebooting the goggles, use the companion to start another update session.

To restore the last working version, open Software Updates and select **Restore version**. A companion containing a newer version can reinstall that version at the next sync. If power failed during installation, reopen Software Updates to recover before launching AR. The updater keeps one previous version and only manages seven application files. It never installs a ZIP supplied by the user or overwrites courses, records, recordings or network settings.

## Releasing and testing

Use the **Release** workflow on this repository. Keep the Android release signing key the same across releases. The job requires the four Android signing secrets, uses the certificate's public key in the updater and signs the manifest with the private key. Changing this key requires installing a companion with the new public key.

Publish a baseline and install its companion. Publish a higher version as the latest non-draft release. Keep the baseline companion installed for the test. A workflow artifact, tag alone, draft, or republished copy of the same version does not test an upgrade.

Each check resolves [the latest Core release manifest](https://github.com/Xalies/GhostGates-Core/releases/latest/download/core-update.txt) over HTTPS. A release without that asset reports no compatible update. The five LF-terminated lines are the format identifier, version, ZIP length in bytes, lowercase SHA-256 and base64 signature. The signature covers the first four lines including their line endings. The ZIP asset is named `GhostGates-Core-Goggles-X.Y.Z.zip` on tag `vX.Y.Z`. If the manifest changes after confirmation, check again. No GitHub token is needed.

The release job builds the native files first, signs the package with JDK 17, then runs `Updates/build.ps1` with Go 1.26, the Android NDK and the public key. The DejaVu Sans bitmap used by the menu is covered by [the font licence](../WiFi/LICENSE-DejaVu.txt).

For an offline test, run `pwsh -File Updates/package/test.ps1 -Fixture <empty-directory>` with a disposable fixture directory. In Linux or WSL, set `CORE_TEST_FIXTURE` to its absolute Linux path, change to `Updates/updater` and run `go test -count=1 ./...` and `go vet ./...`. The tests do not contact GitHub or the goggles.
