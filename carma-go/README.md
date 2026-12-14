# Carma-Go

Play the original Carmageddon campaign on a Retro-Go handheld. Carma-Go uses the Dethrace engine and your own Carmageddon game files.

## Get started

1. Install a Retro-Go build for your handheld that includes Carma-Go.
2. Copy the extracted game files to `roms/carmgeddon/` on your SD card. Keep the original folder structure and check that `DATA/GENERAL.TXT` is present.
3. Open **Carmageddon** in the Retro-Go launcher and select `CARMA.BAT`. If your copy has no BAT file, create an empty `CARMA.BAT` alongside the `DATA` folder.

Game files and soundtrack tracks are supplied separately.

## Controls

| Button | During a race |
|---|---|
| D-pad Left / Right | Steer |
| D-pad Up / Down | Repair / recover |
| A | Accelerate |
| B | Brake or reverse |
| Select or X | Handbrake |
| Start | Cycle chase distance and cockpit, where available |
| Tap Menu | Pause race |
| Hold Menu | Retro-Go game menu |
| Option | Retro-Go options |
| Y | Map |
| L / R | Orbit the chase camera |

In menus, use the D-pad to navigate, A or Start to confirm, and tap Menu to go back.

## Saves

Use Carmageddon's save menu for named career saves. Retro-Go's **Save & Continue** and **Save & Quit** capture the career checkpoint from the start of the current race. Loading restores your career and restarts the race setup.

Both save types are stored under `retro-go/saves/carmgeddon/` when you install the game as shown above. Carmageddon's game settings and keymaps are stored in `retro-go/config/carmageddon/`.

## Soundtrack (Optional)

Copy `MUSIC/Track02.wav` through `Track08.wav` alongside the `DATA` folder. Use the [audio converter](tools/audio_converter/README.md) to prepare compatible WAVs from your own MP3s. You can adjust music and effects independently in Carmageddon's sound settings.

## Handheld compatibility

| Device | What to expect |
|---|---|
| Original ESP32 with PSRAM | Compact assets, chase cameras, limited effects and a simpler pause menu. WAV music is disabled. Expect low frame rates and long loads. |
| ESP32-S3 | Includes cockpit view, effects and optional WAV music. |
| ESP32-P4 | Includes cockpit view, effects and optional WAV music. Runs the best. |

Under **Emulator Options**, 256x160 reduces 3D rendering work while keeping the HUD full size. Try **Balanced** frameskip if you prefer more responsive controls. **Off** draws every race update and can look smoother. Retro-Go's **Scaling** setting controls how the game fits the screen.

Single-player racing and career saves are supported. Cutscenes, multiplayer, action replay, crush damage and Pratcam are unavailable.

## Thanks

- **Stainless Software** and **SCi** for developing and publishing the original Carmageddon in 1997.
- **Dethrace Labs** and its contributors for reverse-engineering the game and building the engine that powers Carma-Go. [Dethrace](https://github.com/dethrace-labs/dethrace)
- **Frank-Carma** for sharing its RP2350 port. Its renderer optimisations, hybrid low-memory mode and WAV streaming helped guide Carma-Go.
