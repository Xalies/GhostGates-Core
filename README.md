# GhostGates Core

Unofficial **augmented-reality racing for the DJI Goggles 3**. Race gates, rings and challenges are
drawn into the goggles' live FPV feed and pinned to real places with GPS, so you fly through them
like real ones. Design a course on a satellite map, fly it, time your laps, and race the ghost of
your best lap.

**This is GhostGates Core**, the free and open version: Free fly, Training, Race and Rings, the ghost, the course
library and editor, Camera PiP and passthrough. The full GhostGates adds more modes (Bugs, Hold, Draw, Chase, Orbit and
Dogfight) and point-to-point courses. It is sold to pay for an analog drone and DJI Goggles N3, so GhostGates can learn
analog and N3 (and multiplayer, if it can be done); once that is paid for, the full version becomes open source under
the same license. A course made in the full version flies in Core too (a point-to-point course is flown as a loop).

It comes as three parts that work together:

- **Goggles**: the AR overlay itself, a small program that runs on the goggles.
- **Android app**: roots the goggles over USB, starts and stops AR, shows
  the drone and course live on a map, and places courses.
- **PC app (Windows)**: a course editor on real satellite maps, a 3D test-fly mode, and a practice
  stream from the PC straight into the goggles.

> This is an unofficial hobby project. It is **not affiliated with or endorsed by DJI**, and it
> roots your goggles. Use it at your own risk. See [disclaimer](#license--disclaimer).

Built on the original [**hambats/g3ar**](https://github.com/hambats/g3ar) project (MIT).

---

## Quick start

1. **Install:** from the latest [release](../../releases/latest), install the APK on your
   phone and run the PC installer, or use the portable exe.
2. **Make courses on the PC** using **New course** in the **⋯** menu. Name the course and place your gates.
   After placing at least two gates, you can use **Create variants** to make Easy, Normal and Ace copies.
3. **Get them on the phone** (not needed with a laptop, see below): open **Sync** in the PC app. With both on the same Wi-Fi, tap **Courses**, then
   **Sync with PC** in the phone app. The PC only answers while that screen is open.
4. **Start AR:** plug the goggles into the phone (OTG adaptor) and tap **Start AR**. The button says
   **Please wait…** for about 30 seconds while the goggles beep 10 times and get ready. When it says **Stop AR**, AR is up
   and you can unplug the phone. The app sends the Avata 2 wallpaper with GhostGates.
   It appears on the disconnected screen during AR. Quitting AR brings back the stock background.
   **With a laptop instead of the phone:** plug the goggles into it, open **Sync** in the PC app and press **Start AR**. When it
   says **AR is on**, unplug the goggles. The laptop needs Google's
   [Platform Tools](https://developer.android.com/tools/releases/platform-tools) (adb).
5. **Pick a course.** AR opens with flight instruments only. Double-press the goggles' **back** button, choose your course under **COURSE** with 5D left/right,
   and press 5D to lay it out. A GPS course goes to its places on the map. Any other is laid out from where the drone
   stands, so put it on the Home Point first, facing north.
6. **Choose a mode on the goggles.** Choosing Free Fly, Training or Race can also resume your last course.
   Training and Race use the course shown in the menu if no gates are out. Other modes can start without a course.
   In Race, set **Course**, **Laps** and **Difficulty** before pressing 5D to confirm. Use **Original** to
   fly the course as drawn. **Easy**, **Normal** and **Ace** use your Windows variants if available.
   The goggles can also generate them from two or more gates.
7. **Finish:** choose **QUIT AR** in the goggles menu.

For your first flights, go high and slow in an open field, with a spotter.

---

## Which drones?

The overlay runs on the **goggles**, not the drone, so it is not tied to one drone. It works with
any drone the Goggles 3 can fly, as long as the drone sends the usual DJI telemetry: GPS position,
height, speed and where the camera points.

| | Status |
|---|---|
| **Goggles** | DJI Goggles 3. Rooting verified on firmware 01.00.1300 and 01.00.1600. |
| **Drone** | Developed and flown with the **Avata 2**. Other drones that pair with the Goggles 3 should work, but are untested. |
| **Controller** | Use the goggles’ 5D button or the RC Motion 3 dial to start a selected run. The FPV Remote Controller 3 keeps its DJI assignments. |


---

## What it does

### In the goggles

- **AR gates and rings** drawn between the live video and DJI's own HUD (about 100 fps). The
  goggles' DVR records the AR too.
- **Pinned to the real world:** gates stay put as you fly, pan and tilt, using GPS and the
  camera's direction. The next gate shows its distance and stands on thin legs, so you can judge how far it is.
- **Loops:** fly laps through gate 1.
- **Modes:**

  | Mode | What |
  |---|---|
  | Free fly | Fly the course; laps are timed from gate 1. |
  | Training | Your best lap's racing line, split times at every gate (green ahead, red behind), how far off centre you flew, and a lap list. |
  | Race | 3-2-1-GO, then 1 to 20 laps. Missed gates are called out; a results panel shows total, laps, top speed and records. |
  | Rings | Rings appear one after another; each one adds time to the clock, more through the middle. How many can you get? |

  Every mode has been checked in the real goggles on the bench (Avata 2 linked, props off, a fixed
  made-up position): each one draws, counts down and starts. They have been played through in the
  simulator but **not yet flown**: passing gates, lap times, the racing line and the results panel
  still need a real flight. Free fly has been flown.

- **Ghost:** a purple dot flies your best lap alongside you.
- **HUD:** lap time and best, next gate and its distance, an arrow to the next gate when it's off
  screen, speed, and height (red over 180 ft). Chirps for each gate, lap and best lap.
- **Goggles menu:** double-press Back, use 5D to choose the mode and settings, then press 5D again or tap the RC Motion 3 dial
  with the menu closed to start a run. Free Fly starts immediately. Reopen the menu to stop a run, drop a gate in Free Fly,
  or quit AR. DJI's menu stays shut while it's open. **Video sync** there lines the gates up with the video. If a gate swings along
  when you turn, adjust it until it keeps still.
- **Passthrough:** press the RC Motion 3's dial twice, or tap the goggles twice, as for DJI's own: the goggles' camera
  fills the screen and the drone's video goes small. The same again goes back. (DJI's own passthrough can't run while
  the AR does, so this one opens in its place.)
- **Camera PiP:** switched from the goggles menu: the goggles' front camera in a small window at the
  top left, over the full-screen drone video. Seen on the bench, not yet in flight.
- **Drop gates in flight:** from the goggles menu or the phone app. A refused drop says why in the
  goggles (`NO GPS`, `COURSE FULL`, ...).
- **Records:** best laps, per-mode records and every finished run are kept on the goggles.
- **Flight recorder:** the goggles keep up to 24 MiB of `.g3r` telemetry for replay on the PC.
  When space runs out, GhostGates removes the oldest completed recordings first. Save a copy of any flight you want to keep.
- **Safe by design:** DJI's normal view keeps running underneath. If the AR stops for any reason,
  DJI's services are put back as they were. Nothing is written to flash; the root lasts until the
  goggles restart.

### Android app

- **One-tap Start AR:** roots the goggles over USB, installs the goggles programs and your courses,
  and starts AR, showing each step until it is up. It runs until you choose Quit AR in the goggles
  menu (or tap Stop AR).
- **Menu (☰)** opens courses, gates, records and logs over the map. Choose modes and control runs on the goggles.
- **Spotter map:** the drone and course live on the phone, with lap times.
- **Live view:** the drone's video on the phone, or on a second screen if the phone has one, at
  30 fps. It is the camera picture as the goggles receive it, without DJI's HUD or the AR. It is
  turned on by Start AR, which restarts the goggles' video once (about 2 s), so start AR before take-off.
- **Courses:** a list of every course on the phone. **Sync with PC** makes the phone and the PC have the same
  courses, both ways, over Wi-Fi: new, changed and deleted ones, and the newest version wins. After the first time it
  syncs by itself whenever **Sync** is open on that PC. **Undo sync** brings back what the last sync changed
  or deleted here (the last 20 are kept). You can also open course files. The bin removes a course from the phone and
  the goggles, and from the PC at the next sync. Start AR copies every course to the goggles. While AR runs, **Send to
  goggles** updates them there, and **Place here** lays out the selected one.
- **Gates:** drop gates where the drone is (or 15 m ahead), or clear the course.
- **Records and logs:** recent results and records, and a log of everything the app does.

### PC app (Windows)

- **Course library:** as many courses as you like, each with its own title: New, Duplicate,
  Delete, and a list to switch between them.
- **Course editor:** lay out square gates and rings on Esri satellite imagery or OpenStreetMap,
  with leg lengths, lap length, heights and headings. Search for your field by name or coordinates.
- **Two kinds of course:**
  - **GPS course:** gates belong to their places on the map and stay there, wherever you take off.
  - **From Home Point:** the course is laid out from where the drone stands, facing north.
- **Test fly:** fly the course in 3D with keyboard and mouse, switch between FPV and chase cameras and time your laps.
- **Sync:** the PC and the phone get the same courses over Wi-Fi while that screen is open. Or save the
  one in the editor as a file.
- **Goggles without the phone:** on the same screen, **Sync goggles** puts GhostGates and every course on goggles plugged
  into the PC, and **Start AR** also starts it.
- **Stream to goggles:** plug the goggles into the PC and practise the course with the 3D view
  shown in the goggles.

---

## Screenshots


### PC: Test fly

Fly the course with a keyboard and mouse in FPV or chase view. You can stream it to goggles plugged into the PC.

![PC Test fly: 3D FPV view with HUD](docs/images/pc-flight.png)

### Android: AR session

This earlier view shows the course and lap timer on the spotter map. Mode selection has since moved to the goggles.

![Android app: AR running, with the menu open over the spotter map](docs/images/android-main.png)

---

## Repository layout

```
GhostGates/
├─ Android/   native Android companion app (package com.xalies.ghostgates)
├─ PC/        Electron + Vite + Three.js desktop app (course editor, test fly, streamer)
├─ Goggles/   goggles-side programs (C, Android NDK) + build.ps1
├─ deps/      DJI link libraries + libjpeg (fetched locally, not committed)
├─ docs/      screenshots and images
├─ LICENSE    GNU AGPL v3.0 only
└─ LICENSE-MIT-g3ar.txt   the original project's MIT notice
```

---

## Build from source

### 1. Goggles programs

Both apps carry the goggles programs, so build these first. They need the Android NDK plus DJI's
link libraries, which can't be redistributed. Fetch them once from your own goggles, then build:

```powershell
cd Goggles
.\tools\fetch_deps.ps1
.\build.ps1
```

The libraries land in the git-ignored `deps/` folder and the programs in `Goggles/out/`, which
both apps read. See [Goggles/README.md](Goggles/README.md) for how the overlay works and how to
run it by hand.

### 2. Android app

Open the [`Android`](Android) folder in Android Studio, sync Gradle (JDK 17, SDK Platform 35),
pick the `debug` variant and **Run**. From PowerShell:

```powershell
cd Android
.\gradlew.bat :app:assembleDebug
```

The APK lands at `Android/app/build/outputs/apk/debug/app-debug.apk`. Android 8.0 or later, with
USB host support (use OTG adaptor from phone to the goggles).

### 3. PC app (Windows x64)

```powershell
cd PC
.\build.ps1
```

The installer and portable `.exe` appear in `PC/release/`; they carry the goggles programs the app
streams with (`g3display`, `g3cap-pc`), so build those first (`.\build.ps1 -Goggles` does both). To
run from source: `npm install`, then `npm run electron:dev`. See [PC/README.md](PC/README.md) for
controls, maps and streaming.

### Releases (GitHub Actions)

[`.github/workflows/release.yml`](.github/workflows/release.yml) builds both apps on a Windows
runner: the goggles programs, the Android APK (with the goggles programs inside) and the PC
installer and portable `.exe`.

- **Actions → Release → Run workflow** builds and publishes a release tagged `v<version>`, with the
  APK, the PC installer and the portable `.exe` attached as separate files. Type a version (such as
  `0.3.0`) or leave it empty to use the PC app's version in `PC/package.json`. Tick **draft** to
  check the release on GitHub before publishing it. The tag is made on the commit that was built.
- **Or push a version tag** (`git tag v0.3.0`, then `git push origin v0.3.0`) for the same thing.
- The version goes into the file names, the PC app and the Android `versionName`. The Android
  `versionCode` is major×10000 + minor×100 + patch, so minor and patch stay 0–99, and each release
  needs a higher version than the last for phones to install it as an update.
- Running it again for a version that already has a release replaces that release's files.
- **DJI's libraries:** the runner has no goggles, so the goggles programs are linked against
  stand-ins with the same names (`Goggles/tools/make_stub_libs.ps1`). Linking only records the
  library names, so the programs are byte-identical to ones linked against the real libraries, and
  the goggles load their own copies at run time. Nothing of DJI's goes into a release.
- **Android signing:** add these repository secrets (Settings → Secrets and variables → Actions):
  `ANDROID_KEYSTORE_BASE64` (the keystore file in base64), `ANDROID_KEYSTORE_PASSWORD`,
  `ANDROID_KEY_ALIAS` and `ANDROID_KEY_PASSWORD`. Make the keystore once and keep it safe: every
  later update must be signed with the same key, or phones refuse to install it over the old app.

  ```powershell
  keytool -genkeypair -keystore ghostgates-release.jks -alias ghostgates -keyalg RSA -keysize 4096 -validity 10000
  ```
  ```powershell
  [Convert]::ToBase64String([IO.File]::ReadAllBytes("ghostgates-release.jks")) | Set-Clipboard
  ```

  Without the secrets the release carries a debug-signed APK instead, and its notes say so.
- The PC `.exe` files are not code-signed, so Windows SmartScreen warns the first time they run.

### On the field

With only a laptop: plug the goggles into it, open **Sync** in the PC app, press **Start AR**, and go on from step 3
(without the phone app's **Place here**). With the phone:

1. Design your courses on the PC. Before you leave, open **Sync** there and the phone app on the same
   Wi-Fi, so the phone has the latest (**Courses** shows them, and when it last heard from the PC).
2. Plug the goggles into the phone and tap **Start AR**. It copies the courses to the goggles; the
   goggles beep 10 times, then the AR appears.
3. Double-press the goggles' back button and choose the course under **COURSE** (5D left/right, then press),
   or select it under **Courses** in the app and tap **Place here**. Unless it is a GPS course, do that with
   the drone on the Home Point, facing north. Pick a mode on the goggles and fly.

Go high and slow for your first flights, in an open field, with a spotter. GPS is good to a few
metres, so leave room around trees and posts.

---

## How it works

- **Rooting:** both apps switch the Goggles 3 from stock USB mode to root ADB with DJI
  Assistant's DUML handshake (then `07/64`). Nothing is written to flash, so it lasts only until
  the goggles restart. On Windows the PC app installs WinUSB on the goggles' DUML interface when
  needed (one admin prompt).
- **Drawing:** the goggles compose the live video, a spare graphics layer and DJI's HUD. The AR
  takes the spare layer, so it sits between the video and the HUD without touching either.
- **Telemetry:** a small hook inside DJI's goggles UI copies the drone's GPS, attitude, camera
  direction and controller buttons to the overlay. Coordinates are never logged: logs and
  recordings hold metres from the first fix only.
- **Streaming (PC):** the PC pushes its own display receiver (`g3display`) to the goggles,
  captures the 3D view as JPEG and streams it over ADB while the goggles' DJI UI is paused.
  Stopping the stream restarts the DJI UI.
- **Shared course format:** courses are plain text (north/east/height in metres, heading in
  degrees, gate size, optional `ring`, `# route: point` for a point-to-point course, and for a GPS course a `# gps:` line with the point they are measured from).

Everything is logged: the goggles (`/data/local/tmp/ghostgates/ghostgates.log`), the phone app (Logs panel)
and the PC app (`%APPDATA%\GhostGates-PC\logs`).

---

## Limitations

- **Outdoors only:** the AR needs a GPS fix to place gates.
- **Lens:** gates are drawn for the Avata 2's lens; other drones may need tuning (see
  [Which drones?](#which-drones)).
- **Attitude rate:** the camera direction arrives 10 times a second, so very fast turns can make
  the gates lag a little.

---

## Credits

- **[hambats/g3ar](https://github.com/hambats/g3ar)**: the original project this is built on, which
  first rooted the Goggles 3 and drew AR race gates in the Avata 2 live feed.
- The wider DJI FPV / goggles reverse-engineering community.
- **[Orbitron](https://github.com/theleagueof/orbitron)** by Matt McInerney, the HUD and menu font,
  also used in both apps, under the SIL Open Font License 1.1 (see `Goggles/fonts/OFL-Orbitron.txt`).

---

## License & disclaimer

Copyright (c) 2026 the GhostGates contributors. Released under the **GNU Affero General Public
License v3.0 only** (AGPL-3.0-only). See [LICENSE](LICENSE). If you run a modified version
for others over a network, you must offer them its source too.

It is built on the original [hambats/g3ar](https://github.com/hambats/g3ar), released under the MIT
License; that notice is kept in [LICENSE-MIT-g3ar.txt](LICENSE-MIT-g3ar.txt).

The license covers this project's own code only. The Orbitron font (`Goggles/fonts/`, baked
into `Goggles/src/font_orbitron.h`, and copied to `PC/src/fonts/` and `Android/app/src/main/res/font/`) keeps its own SIL Open Font License 1.1. It does **not** cover DJI's libraries,
firmware or trademarks, which remain the property of their owners. This is an unofficial
hobby project and is not affiliated with or endorsed by DJI. Rooting your goggles and
flying are done at your own risk.
