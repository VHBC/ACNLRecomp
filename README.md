# Animal Crossing: New Leaf recomp: the program

The program that runs the statically recompiled game: the recompiled game's code, the project's own stand-in for the
console's system (kernel, services, storage, memory, clock), its sound and graphics chips, the game's own window and
launcher on the PC, and the native side of the phone app. The native mods are part of it.

It grew out of the Azahar emulator (through AzaharPlus) and is licensed the same way: GPLv2 or any later version,
see `LICENSE.txt` and `misc/licenses`. No game data is in this repository.

## Layout

| Folder | What it is |
| --- | --- |
| `src/core/arm/recomp` | the recomp runtime: `os/` the console's system, `native/` the mods |
| `src/acnl_video` | the graphics chip's stand-in and the Vulkan and OpenGL renderers |
| `src/acnl_audio` | the sound chip's stand-in and the way out to the speakers |
| `src/acnl_input` | keyboard, controllers, mouse |
| `src/acnl_settings` | the settings and their file |
| `src/acnl_window` | the PC window, launcher and in-game menu (Qt) |
| `src/acnl_app` | the PC program's entry point |
| `src/common`, `src/core` | general helper code and the frame the parts hang in |
| `src/android` | the phone app |
| `src/network`, `src/web_service` | used only by the phone app's multiplayer screens |
| `externals` | the libraries the program is built with |

## Playing

1. Download the latest release from this repository's
   [Releases](https://github.com/VHBC/ACNLRecomp/releases) and unzip it anywhere.
2. You need your own copy of Animal Crossing: New Leaf - Welcome amiibo (USA), dumped from your 3DS and decrypted
   (`.3ds`, `.cci`, `.cxi` or `.cia`; GodMode9 can decrypt it).
3. Drag the dump onto `ACNL.exe`, or start ACNL.exe and press Play. The first time, it offers to make the game's
   code from your dump. This takes 5 to 20 minutes and happens once; after that the game starts straight away.

The release has no game code in it: the recompiler ([acnl-recomp](https://github.com/VHBC/acnl-recomp)) comes with
it and makes the game's code on your own computer. More in the release's `README.txt`.

## Building

The build scripts, the recompiler and the tools are in the project's other repository ([acnl-recomp](https://github.com/VHBC/acnl-recomp)); its
`NATIVE_MODS.md` describes the build and test cycle.
