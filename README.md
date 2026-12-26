# TomiVR - native stereo VR for Tales of Monkey Island

Renders the real 3D scene twice, once per eye, with full 6DOF head tracking. You can look all the way around
and lean into the scene. Works with all five GOG episodes (tested against the executables of that release).
No game file is modified: the mod is three extra files next to each `MonkeyIsland10x.exe`.

## Build

Open `TomiVR.sln` in Visual Studio 2022 (workload "Desktop development with C++") and build **Release | x86**.
Everything needed is in `third_party`. The result is in `bin\Release`.

## Install

    powershell -ExecutionPolicy Bypass -File Install.ps1
    powershell -ExecutionPolicy Bypass -File Install.ps1 -Uninstall

`-Game "D:\..."` selects another game folder. If Windows refuses to write there, use an administrator prompt.
By hand: copy `d3d9.dll`, `openxr_loader.dll` and `TomiVR.ini` into each `Tales of Monkey Island N` folder.

## Play

1. Connect the headset first, and make sure its software is the active OpenXR runtime. The game is a 32-bit
   program, so the runtime must support 32-bit applications (Virtual Desktop's and SteamVR's do).
2. Start an episode as usual. The picture keeps running if another window gets the focus, but controls
   only work while the game window has it.

Without a headset the game simply runs as normal. `TomiVR.log` next to the exe says what happened.

| Key | Action |
| --- | --- |
| Home | Recentre |
| Page Up / Page Down | World scale (saved) |
| End | Level horizon on/off |
| Insert | Save both eye images as `TomiVR_left.bmp` / `TomiVR_right.bmp` |

| Controller | Action |
| --- | --- |
| Point | Move the cursor |
| Trigger | Click |
| Stick | Walk (WASD) |
| Grip | Run (Shift) |
| A / X | Inventory |
| B / Y | Menu (Esc) |
| Stick click | Recentre |

Mouse and keyboard work as always. Settings are explained in `TomiVR.ini`.

## Good to know

- The game was built for fixed cameras. Looking far away from the original view can reveal places where the
  artists built nothing.
- You see the scene from where the game's camera is, so camera cuts and pans move you too.
- The cursor only reaches the area the original camera sees, because that is where the game accepts clicks.
  The cursor, menus and text lie on a plane that covers exactly this area, so in zoomed-in shots text is small.
  `UIScale` enlarges it, but the cursor then no longer lines up with objects in the scene.
- Depth of field is off by default (`DepthOfField=1` restores it).
- GOG Galaxy's in-game overlay does not work together with the mod. Early builds crashed when Galaxy started the game;
  now the overlay does not find Direct3D and stays off.

## How it works

| File | Purpose |
| --- | --- |
| `src/dllmain.cpp` | `d3d9.dll` proxy entry points, crash logging |
| `src/D3D9.cpp` | Upgrades the game to D3D9Ex, shares the eye images with D3D11, mirror window |
| `src/Engine.cpp` | Finds engine functions by signature, renders each frame once per eye with replaced cameras |
| `src/OpenXR.cpp` | Session, head tracking, controllers, submission |
| `src/Common.*` | Settings, logging, matrices |

The engine's cameras are changed only while drawing and restored afterwards, so game logic never sees the headset.
To work without a headset, set `[Simulate] Enabled=1` and press Insert to save what each eye sees.

Third-party: MinHook (BSD 2-clause) and the Khronos OpenXR loader (Apache 2.0).
