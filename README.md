# DisplayXR Hand Mouse

Use an Ultraleap hand as the Windows mouse, so every part of the **DisplayXR Shell**
(launcher, window bars, 2D apps under it) can be driven touch-free.

| Hand | Gesture | Does |
|---|---|---|
| Primary (right by default) | move | moves the cursor |
| Primary | pinch | left button down; keep pinching and move to drag; open to release |
| Other hand | pinch and open | right click |
| Other hand | pinch and move | scroll (up/down and sideways) |
| | Ctrl+Alt+H | pause / resume |

The cursor follows the **index knuckle**, which stays still through a pinch, and the
cursor is held where a pinch began until the hand really moves, so clicks land where you
point.

It pauses on its own while the DisplayXR **model viewer** or **splat viewer** is the
foreground window. Those read hands themselves through `XR_EXT_hand_tracking`, and one
pinch would otherwise orbit them and click as well.

## Requirements

- Windows 10/11, an Ultraleap camera (Leap Motion Controller 2 tested) and the
  Ultraleap Hand Tracking software (it provides `LeapC.dll`; nothing of Ultraleap's is
  shipped here, it is loaded at run time from `C:\Program Files\Ultraleap`).
- Desktop tracking mode (camera on the desk looking up). The DisplayXR Ultraleap provider
  keeps the service in Desktop mode; this tool never changes the mode.

## Build

`build.bat` (Visual Studio 2022 Build Tools, x64). Output: `build\hand_mouse.exe`.

## Run

```
hand_mouse.exe                         drive the primary monitor
hand_mouse.exe --monitor 1             drive another monitor (the list prints at start)
hand_mouse.exe --left-handed           left hand points, right hand scrolls
hand_mouse.exe --box 130,130,340       hand box: half-width, bottom, top (mm above the camera)
hand_mouse.exe --pinch 22,38           pinch enter / exit distance (mm)
hand_mouse.exe --ignore none           never auto-pause (or a comma list of .exe names)
hand_mouse.exe --dry-run               print what it sees, send no input
```

## Limits

- It is a mouse, not a 3D pointer: it drives the 2D cursor, which the shell already
  understands. In-shell gestures (grab a window in depth, resize with two hands) would
  belong in the shell itself.
- Some elevated windows ignore synthesized input from a non-elevated process (Windows
  UIPI). Run it elevated if those matter.
