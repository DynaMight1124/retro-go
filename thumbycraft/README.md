# ThumbyCraft for Retro-Go

A Minecraft-style 3D voxel survival and creative game for ESP32 handhelds running **Retro-Go**. Everything is rendered in real time by a dual-core CPU raycaster — no GPU required — with procedural worlds, crafting, mobs, redstone, music, and persistent saves.

## Features

- **Infinite procedural worlds** across 8 biomes (plains, forest, desert, taiga, swamp, mountains, jungle, savanna) with caves, lava, water, and structures
- **Survival & Creative modes** with mining, block placement, health, tools, bows/arrows, and fly mode
- **Crafting, furnaces & chests** with loot and persistent world edits
- **Passive & hostile mobs** plus a day/night cycle and drifting clouds
- **Redstone & contraptions** including TNT, pistons, doors, trapdoors, ladders, pressure pads, levers, and torches
- **Built-in soundtrack & sound effects** (procedurally synthesized — no external audio files needed)
- **4 world save slots** with preview thumbnails and configurable auto-save
- **Persistent in-game settings** (control scheme, Invert Y, FPS readout, render toggles, audio, and auto-save)

## Setup

ThumbyCraft is self-contained and requires **no ROMs or external asset files**.

1. Flash a Retro-Go build that includes the `thumbycraft` app for your device.
2. Create a file called 'ThumbyCraft.sh' and place in roms/thumbycraft on the SD card.
3. Select **ThumbyCraft** from the Retro-Go launcher.
4. On the title screen, use the **D-Pad** to choose **New World** (or an existing save slot) and press **A** to start.

Worlds and settings are stored automatically on your SD card under:
```text
/retro-go/saves/thumbycraft/
```

### Hardware Support

ThumbyCraft automatically tunes its view distance and world window to match your handheld's chip:

| Chip Family | World Window | Draw Distance |
| --- | --- | --- |
| **ESP32** (e.g. CYD) | `24 × 64 × 24` | 22 blocks |
| **ESP32-S3** (e.g. Crokpocket) | `32 × 64 × 32` | 30 blocks |
| **ESP32-P4** | `64 × 64 × 64` | 60 blocks (full upstream parity) |

## Controls

ThumbyCraft maps the original 4 action buttons + Menu toggle onto standard Retro-Go controls:

| Retro-Go Button | ThumbyCraft Action |
| --- | --- |
| **D-Pad** | Look / Move (depends on selected control scheme) |
| **A** | Action / Confirm (mine, attack, or jump depending on scheme) |
| **B** | Secondary Action / Back (place, use, or look-modifier depending on scheme) |
| **Select** (or **L**) | Left Shoulder (`LB`) |
| **Start** (or **R**) | Right Shoulder (`RB`) |
| **Menu** (tap) | Open / close the **in-game menu** (Inventory, Craft, Controls, Save/Load, Options) |
| **Hold Menu + Select / Start** | Cycle hotbar slot left / right |
| **Hold Menu + A** | Toggle Fly mode (Creative mode only) |
| **Option** | Open the **Retro-Go system menu** (display scaling, exit to launcher, etc.) |

### Control Schemes

You can switch between **6 built-in control schemes** at any time from **Menu → Controls**:

- **Classic** — `Select`/`L` walk, `Start`/`R` jump, D-Pad look
- **Classic flip** — `Start`/`R` walk, `Select`/`L` jump, D-Pad look
- **Walk + strafe** — D-Pad moves/strafes, hold `Select`/`L` to look, `Start`/`R` jumps
- **Walk + turn** — D-Pad moves/turns, hold `Select`/`L` to pitch, `Start`/`R` jumps
- **Console + turn** — D-Pad moves/turns, hold `B` to look, `A` jumps, `Select`/`L` places, `Start`/`R` breaks
- **Console + strafe** — D-Pad moves/strafes, hold `B` to look, `A` jumps, `Select`/`L` places, `Start`/`R` breaks

Your chosen control scheme is saved automatically and persists across restarts and new worlds.

## Saving Worlds & Settings

- **Save / Load World**: Open the in-game **Menu** and choose **Save world** or **Load world** to pick one of the 4 slots. (Retro-Go's generic save-state menu is not used — always save via the in-game menu.)
- **Auto-Save**: Configurable in the in-game menu (`Off`, `60s`, `Idle`, or `Event`). Auto-save runs automatically once a world has been saved to a slot.
- **Settings**: Changes made in the in-game menu (control scheme, Invert Y, Show FPS, Far LOD, Ground cover, Interlace, Low-res, Torch light, Music, Volume, and Auto-save) are saved automatically to `settings.bin` when you close the menu.

## Credits & Acknowledgements

- **Original ThumbyCraft**: Created by [austinio7116](https://github.com/austinio7116/ThumbyCraft) for the TinyCircuits Thumby Color. All core gameplay, world generation, raycasting engine, and procedural audio come from the original project.
- **Settings Persistence**: `settings.bin` persistence design ported from [chrisdiana/ThumbyCraft](https://github.com/chrisdiana/ThumbyCraft).
- **Retro-Go**: Built for the [Retro-Go](https://github.com/ducalex/retro-go) ESP32 handheld firmware platform by ducalex and contributors.
- Inspired by *Minecraft* (Mojang) and *Minecraft 4K* (Markus Persson).
