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
2. Start an episode as usual. You can use other windows meanwhile, or minimise the game: the motion
   controllers keep working and leave the desktop mouse alone. Mouse and keyboard only reach the game while its window
   has the focus, and then the controllers move the desktop mouse.

Without a headset the game simply runs as normal. `TomiVR.log` next to the exe says what happened.

| Key | Action |
| --- | --- |
| Home | Recentre |
| Page Up / Page Down | World scale (saved) |
| End | Level horizon on/off |
| Q / E | Turn the view left / right while walking around |
| Delete | Follow camera on/off (until the game is closed; no effect in first person) |
| Insert | Save both eye images as `TomiVR_left.bmp` / `TomiVR_right.bmp` |

| Controller | Action |
| --- | --- |
| Point | Move the cursor |
| Trigger | Click; in first person, while that hand touches something: use it |
| Left stick | Walk; forward is away from the camera, or in first person where you look |
| Right stick | Turn the view |
| Grip | Run (Shift) |
| A / X | Inventory |
| B / Y | Menu (Esc) |
| Stick click | Recentre |
| Both sticks clicked together (L3 + R3) | First person on/off (saved) |

While you walk around, the view follows Guybrush over his shoulder instead of cutting between the game's fixed
cameras. Cutscenes, conversations and close-ups keep the cameras their directors chose. Where Guybrush is not being
walked around, both sticks act as WASD. Distance, height, shoulder and turning are in the `[Camera]` section of
`TomiVR.ini`; `Follow=0` brings the fixed cameras back.

First person shows the same parts of the game through Guybrush's eyes, and the view turns only when you turn it. Click both
sticks together to switch, or set `FirstPerson=1`; `EyeHeight` makes you taller or shorter. Look down and you see his body;
his arms and hands (or hook) follow the motion controllers. Without controllers his arms move as in the original game.
`ShowBody=0` hides him completely.

First person is roomscale: walk around your room and Guybrush walks along, so he stays under you. Where the floor of the game goes up or
down, such as on stairs, so does your view. He cannot follow through walls and furniture; if you go there anyway he waits at the edge, and
when you walk on with the stick you are brought back to him. `Roomscale=0` turns this off. Switching between first and third person
recentres the view on where you stand, still looking the same way. In third person, walking around your room only moves your view.

In first person you can also use things by hand. Whatever his hand touches lights up, its name appears above the hand and the
controller vibrates; pull the trigger of that hand to use it. Meanwhile the cursor
is hidden and the other hand can neither touch nor click anything. Lean over or crouch for things that are low or a little too far away. The
cursor still works, and is needed for what is out of his reach. `Vibration` in `TomiVR.ini` sets how strong the vibration is (0 = off). In third person there is only the cursor.

While you walk around you can point at anything you see: the area the cursor moves in turns along when you point past its
edge, or without controllers when you look past it. Menus and the inventory open in front of you.
The cursor lies in the scene, on the first surface in its way. In menus, the inventory and conversations it lies on the plane
with the buttons. Subtitles and other text do not follow it: they stay straight ahead, and come round only when you turn so far
that you would not see them.
The eight nearest characters and the things they hold cast real shadows, away from the light that falls on Guybrush. `Shadows` in `TomiVR.ini`
sets how dark they are; 0 brings back the round spots of the original.

The cursor is steadied while your hand is nearly still; `CursorSmoothing` in `TomiVR.ini` sets how much (0 = off).

Mouse and keyboard work as always; WASD is relative to the view. Settings are explained in `TomiVR.ini`.

## Good to know

- The game was built for fixed cameras. Looking far away from the original view can reveal places where the
  artists built nothing.
- In cutscenes you see the scene from where the game's camera is, so camera cuts and pans move you too.
- The logos that open episode 1 are shown in a window, like a diorama, because nothing was built around them.
- The follow camera moves closer when it would leave the area around the walkable floor. It does not know about
  walls or props as such, so it can still end up inside one now and then: turn the view, or press Delete.
- Where Guybrush is not being walked around, such as in close-ups and conversations, the cursor only reaches the area the original
  camera sees, because that is where the game accepts clicks. While you walk around it goes wherever you point.
  Menus and text lie on a plane that covers exactly this area, so in zoomed-in shots text is small.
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
| `src/Script.cpp` | Follow and first person camera, shadows: a Lua script that runs inside the game's own scripting engine |
| `src/Body.cpp` | Guybrush's body in first person: poses his skeleton (arm IK) while a frame is drawn |
| `src/OpenXR.cpp` | Session, head tracking, controllers, submission |
| `src/Common.*` | Settings, logging, matrices |

The engine's cameras are changed only while drawing and restored afterwards, so game logic never sees the headset.
The follow camera is the exception: it is a real camera in the scene, on top of the game's camera stack, so that walking
and clicking match what you see. It is taken out of the stack before the game saves.
To work without a headset, set `[Simulate] Enabled=1` and press Insert to save what each eye sees.

Third-party: MinHook (BSD 2-clause) and the Khronos OpenXR loader (Apache 2.0).
