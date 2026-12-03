# Project A (Windows 10 Mobile "ArcadiaArm", Android 4.4.4) - touch, keys, Home

Read off services.odex / framework2.odex (AppInputRouter, VirtualInputDevice, InputEvent) and a real boot log. Not yet run on a device.

* The guest never opens `/dev/input/event0`. For every app display `AppInputRouter` makes a `VirtualInputDevice` (named after the package, forced
  to that display) and asks the RAT for the app's `UserInput` channel. It `read()`s exactly 28 bytes per event: 7 native-endian int32 =
  `type, state, id/scancode, absX, absY, relX, relY`. Types: KEY 0, TOUCH 1, FOCUS 2, SCROLL 3, HOVER 4. Touch: state 0 = up, other = down/move,
  `id` = pointer id (5 pointers max). Key `id` is a **Windows virtual-key code** (`/system/usr/keylayout/AppTemplate.kl`: HOME 44, BACK 166, volume 174/175).
* Events of an app whose display is not the focused one are dropped by the guest. A FOCUS record (state 1, assumed) is what Windows sends when an app
  comes to the front.
* Host side here: `InputService` (app) serves `dev/aemu_adssinput` when the tree is a Project A one and streams the records; `adss.h` (guest shim)
  connects to it and writes them into the NEWEST live `UserInput` channel (the foreground app), sending FOCUS when a channel appears or the newest dies.
  Limitation: bringing an old app back to the front does not create a channel, so events keep going to the newest one.
* Unverified: absX/absY are assumed to be pixels of the app display (720x1280).
* Home: `Home.apk` (com.example.android.home) died in `Home.onCreate` -> `WallpaperManager.peekWallpaper` because `config_enableWallpaperService` is
  false in framework-res (no `wallpaper` service). `ProjectAFramework` flips the bool in place (stored `resources.arsc`, CRC rewritten).
* Channel creation failed with -1 (0x80070015) for Home's IntentChannel / DisplayChange / BackgroundIntentChannel after ~50 channels: the shim's tables
  (48 connections, 64 servers, 32 descriptor slots) are raised to 256 / 128 / 128. (Cause assumed from the counts, not confirmed.)
