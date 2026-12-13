# GhostGates PC

A track editor for the GhostGates goggles, with basic flying to try a layout. It is not a simulator. The tabs along the top follow the usual workflow, but any can be opened at any time, and test flying is optional:

1. **Design**: lay out the gates, on a map of the real field if you like. The app opens here.
2. **Test fly**: fly the track to get a feel for it. It times laps from gate 1 and keeps your best one. The drone starts on the Home Point or, in a GPS course, in front of gate 1. Changing the track clears the best lap.
3. **Sync with phone**: while this screen is open, the PC and the phone app make their courses the same over Wi-Fi. The phone copies them to the goggles, where you pick one in the goggles menu (or place it from the phone). Training on the goggles (pick **Training** in the phone app) races the ghost of your best real lap.

**Test fly** streams the PC's FPV view to goggles plugged into the PC (Stream to goggles). **Controls** sets up the controller.

## Windows desktop app

On Windows x64, run `GhostGates-PC-Setup-<version>-x64.exe` for a per-user installation with Start menu and desktop shortcuts. Use `GhostGates-PC-Portable-<version>-x64.exe` to run directly. Both include Electron and the SDL library for direct Steam Controller input.

To rebuild the executables, run `.\build.ps1` from this folder with 64-bit Node.js on Windows (it installs dependencies if needed, then packages). Options: `-Clean` for a fresh build, `-Goggles` to also rebuild the goggles binaries, `-Dev` to launch the dev app, `-SkipInstall` to skip npm install. The underlying commands are `npm install` and `npm run package:win`. The installer and portable EXE appear in `release/`. The default build is unsigned unless a Windows signing certificate is configured.

The editor, test flying and controller support are included. Streaming to the goggles uses a separate Android Platform Tools installation.

## Run

Use Node.js 22.12 or later. From this `PC` folder run `npm install`, then use one of these commands.

| Command | Opens |
|---|---|
| `npm run dev` | Browser app at `http://localhost:5180` |
| `npm run electron:dev` | Desktop development window with live reload |
| `npm run electron` | Desktop app built from the production bundle |

## Controls

When running from source on Windows, run `npm run setup:steam` once for direct Steam Controller input in Electron. Connect the controller and focus the desktop window. The sidebar shows **Steam Controller (direct HID)** when it is detected. When Steam or the Steam Controller Mapper is running, GhostGates waits for its standard gamepad output. The browser also uses standard gamepads.

**Flight Controls** shows the stick inputs and lets you adjust dead zones and invert pitch. The 2026 Steam Controller's right trackpad can take over pitch and roll while the right stick is centred.

**Auto** uses Acro with a controller and Angle with keyboard or mouse. In Acro, the right stick changes rotation rate and the quad keeps its attitude when you release the stick. In Angle, the right stick sets a tilt and the quad levels out when released. Both modes use the same manual throttle. Its centre position gives level-hover thrust. Pitching forward redirects lift into acceleration, so add throttle to hold height in forward flight.

Click the viewport to capture the mouse, or press a button on a connected Xbox 360 controller to wake it in the browser.

| Keyboard and mouse | Xbox 360 / Steam Input | Action |
|---|---|---|
| W / S | Left stick up / down | Increase / decrease thrust |
| A / D | Left stick left / right | Yaw |
| Mouse or I / K and J / L | Right stick | Pitch and roll |
| 1 / 2 | Y switches | FPV / chase camera |
| Enter / Backspace | A / B | Start flying / back to the start |
| Esc | Start | Pause / resume simulation |

## Track editor

Open **Design** and click the grid to place a gate. Each leg is labelled with its length, the list shows each gate's distance from the one before and the lap length, and grid squares are 10 m. With **Face along the course** on, a new gate points in from the previous one.
 Heading is clockwise from north. Dragging the ground moves the view (right-drag does in any course), Shift+right-drag turns and tilts it, Q and E rotate it, T toggles a top view with north up, H goes back to the course, and the mouse wheel zooms. **Keyboard shortcuts** under the view lists all keys.

**Colour** (under the gate's size): pick one of eight colours for the selected gate, or, with none selected, for the next gates you place. **Use for every gate** colours the whole course. The goggles draw each gate in its colour; green is the default. In **Test fly**, as in the goggles, gates fade and get a little darker with their place in the order, so the next one stands out.

**Map**: search for a place (OpenStreetMap's Nominatim; no account needed) or paste coordinates or a map link with `@lat,lon` in it, and the field is laid over Esri satellite imagery (**Satellite**) or OpenStreetMap (**Street map**). The map loads round wherever the view is; it reaches about 650 m from the view, sharper near the middle. The map also shows when you test fly, in place of the made-up trees. Tiles are cached for 30 days in the app's user data folder (`map-tiles`), and the map credits stay in the corner of the view.

Two kinds of course on a map:

- **GPS course**: each gate belongs to its place on the map, and the goggles put it there wherever the drone is. Moving the view, the grid or the map never moves the gates, and there is no Home Point. The gates can be up to 400 m apart. Searching for a place further away offers to start a new course there. Heights count from where you take off. The goggles' GPS is good to a few metres, so allow for that next to trees and posts.
- **From Home Point** (default): the map is a backdrop for designing. On the field, the course is laid out from where the drone stands, so stand it on the Home Point (the yellow ring) facing north (up on the map) before **Place here**. Drag the ring, or use **Move the Home Point** and click the map, to move it while the gates stay over the same ground. Drag empty ground to slide the map under the course; with no gate selected, the arrow keys nudge it 1 m (0.25 m with Shift). Gates go within 200 m of the Home Point.

**Square gate** or **Ring** (or G) picks the shape of the next gate, or of the selected one. A ring counts a pass inside its circle; its size is its diameter. Gate 1 is the start/finish: it has a chequered banner on the PC and in the goggles.

Click a gate to select it, in the view or in the list. Drag it or use the arrow keys to move it (1 m, or 0.25 m with Shift), Shift+drag to change its height, or edit its height, heading and size in the sidebar (and its north and east from the Home Point, unless it is a GPS course). R and F raise and lower it, Z and X turn it (hold Shift for small steps), [ and ] step through the gates, Del removes it and Esc deselects. With nothing selected, the same keys set up the next gate. **Undo** (Ctrl+Z) steps back through every change. The course is kept between sessions.

**Courses** (top of Design): every course you make is kept, each with its own title. Pick one in the list to edit it. The **⋯** menu beside it has the rest: **New course** starts an empty one (on the same map), **Rename**, **Duplicate** copies the one in the editor, **Face all gates along the course**, **Remove all gates**, and **Delete course** (save it as a file first to keep it; the next sync deletes it on the phone too). Titles are unique: a title already in use gets a number. Undo works within the course in the editor.

**Sync with phone** lists the courses that have gates and says what the last sync did. Sync works both ways: a course added, changed, renamed or deleted on the PC or the phone is so on the other one too. When both have changed a course, the newest version wins. **Undo sync** (on both sides) brings back what the last sync changed or deleted there; that is then the newest version, so the other side gets it back as well.

While this screen is open, and only then, the app answers the phone app's **Sync with PC** over the local Wi-Fi (UDP 47321), and takes changes from any GhostGates phone app on that network. Once it has synced with this PC, the phone app does it again by itself while it is open. An older phone app still gets the courses, but sends nothing back. The messages are described in `electron/track-share.js`. Opening and closing the port and every transfer are written to `phone.log` in the app's logs folder.

**Save file** (under Sync with phone, **Use a file instead**) downloads the course in the editor as a file named after it. The phone app can open it too (**Open file**, or share it to the app). The file uses north, east and height in metres, heading in degrees and gate size in metres; a ring has the word `ring` after its size, and a gate with its own colour ends with `#RRGGBB` (older versions of the apps and the goggles read that as a comment, so they still open the file).

A course with a location has a `# gps:` line (GPS course) or a `# map:` line (from Home Point) with the latitude and longitude, in degrees, of the point the gates are measured from, which is the Home Point in the second kind; the goggles act on `# gps:` and ignore `# map:`. A point-to-point course has the line `# route: point`; versions before 0.2.19 skip it and fly the course as a loop.

```text
# gps: 52.0718116 -1.0142991
N 15.00 0.00 10.0 0.0 4.0
N 40.00 25.00 10.0 90.0 4.0 ring
```

**Open a file…** (in the **⋯** menu) adds these files to the library, and goggles `course.txt` files too. The goggles store latitude and longitude in radians. Such a file becomes a GPS course: the gates keep their recorded places, heights and headings.

## DJI Goggles 3

Open **Test fly** (desktop app only). While it is open the app scans for the one connected Goggles 3 and shows "Goggles connected" — there is no device picker. **Stream to goggles** does everything in one press: if the headset is still in stock USB mode it switches it to root ADB first (one Windows admin prompt), then streams. The ADB/root detail is kept out of the UI.

After a restart the goggles are in stock USB mode with no ADB. **Enable ADB** switches them to root ADB over USB with the same DUML command as the Android app (DJI Assistant's handshake, then 07/64). Nothing is written to flash, so it lasts until the goggles restart. It also sets SELinux permissive on verified firmware (1300 and 1600). On Windows the command needs WinUSB on the goggles' DUML interface (MI_04). If another driver owns it, the app asks for administrator approval once and installs WinUSB. Each step is logged to `goggles.log` in the app's logs folder (`%APPDATA%\ghostgates-pc\logs` on Windows). Set `GHOSTGATES_ADB` to the full path of `adb.exe` to override discovery.


**Stream to goggles** sends the FPV view to rooted DJI Goggles 3 over ADB TCP. The app pushes its own display receiver (`g3display`, built by `..\Goggles\build.ps1`) to the goggles, captures the Three.js viewport as JPEG, and streams it at up to 30 fps (`electron/g3display.js`, `src/g3display/`). While streaming, the goggles' own DJI UI (`dji_arhome`) is paused. **Stop stream**, the goggles unplugging, or quitting the app stops the receiver and restarts the DJI UI. Every step (each adb call, the receiver's replies, status changes, stop) is written to `g3display.log` in the app's logs folder (`%APPDATA%\GhostGates-PC\logs` for the installed app), as well as to the console with a `[g3display]` prefix.

Set aside for now, with their code kept for later: head tracking (the goggles have no `libandroid.so`, so `g3display` is built without the Android sensor API), the goggles' live view on the PC (`npm run setup:goggles` builds its capture helper), the goggles run controls and the fullscreen monitor.
