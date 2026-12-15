# GhostGates in Android Studio

1. In Android Studio, open this `Android` folder. It contains `settings.gradle.kts` and the `app` module.
2. Sync Gradle. Use the Studio bundled JDK or JDK 17 and install Android SDK Platform 35 when prompted.
3. Select the `app` run configuration and the `debug` build variant. Pick an emulator or an Android 8.0+ device and click **Run** or **Debug**.
4. Plug in the goggles and tap **Start AR**. You can set breakpoints in `MainActivity.java` and `SpotterView.java` and use the Logcat filter `package:com.xalies.ghostgates` (`.core` for GhostGates Core).

**Start AR** opens a flight instruments view on the goggles. Choose the mode and control the run there.
The phone can still sync courses, place one explicitly, manage gates and show the live view, map and records.
Reconnecting the phone leaves the goggles' selection alone.
The APK carries `ghostgates-avata-2.jpg` with the AR software. Start AR sends changed files.
The app also preserves course group labels from Windows so the goggles can offer the saved
versions in Race. Difficulty labels in Records are read-only.

The app turns with the phone: upright the buttons are at the bottom, on its side in the top bar (`MainActivity.arrange`).
Colours are in `res/values/colors.xml`, with the same names as the PC app's `PC/src/tokens.css`.

`ArState.java` decides what the Start AR button says. AR itself only runs about 30 s after the app launches `ghostgates.sh`, which writes how far it is to `phase` on the goggles (`beeps`, `video`, `display`, `draw`, `restore`), so the button stays on **Please wait…** until AR is up, and a card says that the beeps and the blank screen are normal. The steps are in Logs. If the goggles tell no phase, the button still waits for AR, for up to 60 s.

Both variants appear in the launcher as **GhostGates Core** and use the Android package ID `com.xalies.ghostgates.core`.
 Both drive real goggles and carry the goggles programs from the `Goggles` folder in this repo (`../Goggles/out`), so build those first (`Goggles/build.ps1`).

From PowerShell in this folder, the equivalent build command is `.\gradlew.bat :app:assembleDebug`. The APK appears at `app/build/outputs/apk/debug/app-debug.apk`.
