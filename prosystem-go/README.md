# prosystem-go (Atari 7800 for Retro-Go)

**prosystem-go** is an Atari 7800 ProSystem emulator natively integrated into [Retro-Go](https://github.com/ducalex/retro-go) for ESP32, ESP32-S3, and ESP32-P4 handhelds.

## Features

- Full-speed emulation on **ESP32**, **ESP32-S3**, and **ESP32-P4** targets
- Automatic **NTSC (60 Hz)** and **PAL (50 Hz)** region detection
- **TIA** and **POKEY** audio support (e.g. *Ballblazer*, *Commando*)
- Support for standard and bankswitched cartridges (SuperCart, SuperCart RAM/ROM/Large, Activision, Absolute, SOUPER)
- **Save states**, **cold resume**, and **screenshots**
- Automatic **160A/160B** and **320A/320B** video mode switching

## Setup

### 1. ROMs
Copy your Atari 7800 ROMs (`.a78` or `.zip`) to the following folder on your SD card:

```text
/roms/a78/
```

### 2. Optional BIOS
A BIOS is **not required** to play games. If you want the original Atari 7800 boot screen, copy the BIOS files to your Retro-Go BIOS folder on the SD card:

```text
/retro-go/bios/7800 BIOS (U).rom   # NTSC (USA)
/retro-go/bios/7800 BIOS (E).rom   # PAL (Europe)
```

## Controls

All standard 1-button and 2-button Atari 7800 joystick controls and console switches are mapped to standard Retro-Go handheld buttons:

| Handheld Button | Atari 7800 Function |
| --- | --- |
| **D-Pad** | Joystick Directions |
| **B** | Fire 1 (Left button) |
| **A** | Fire 2 (Right button) |
| **SELECT** | Console Select (cycle game mode / options) |
| **START** (short press) | Console Pause |
| **START** (hold ≥ 0.6s) | Console Reset (start / restart game) |
| **MENU** | Retro-Go Game Menu (Save, Load, Reset, Exit) |
| **OPTION** | Retro-Go Options & Emulator Options |

> **Note on Console Reset:** On the Atari 7800, Console Reset is a software-polled switch (not a hardware reboot) that many games use to start a new game or restart from Game Over. Holding **START** for ~0.6 seconds triggers Console Reset.

> **Note on Light Gun games:** Titles that require the Atari XG-1 Light Gun (*Alien Brigade*, *Barnyard Blaster*, *Crossbow*, *Meltdown*, *Sentinel*) can navigate menus via console switches, but in-game aiming/shooting is not supported by the ProSystem core.

## Emulator Options

Open **Options → Emulator Options** from the Retro-Go menu to configure Atari 7800-specific settings (saved automatically):

- **Difficulty** (`Beginner (B)` / `Advanced (A)`): Controls the Atari 7800 Player 1 (Left) console difficulty switch. Some games use this switch to change difficulty, speed, or rules. *(The Player 2 / Right switch is kept at Advanced internally for compatibility with games such as Tower Toppler.)*
- **Audio LPF** (`Off` / `On`): Enables a low-pass audio filter to soften sharp high-frequency TIA/POKEY square-wave edges on small handheld speakers.


## Credits & Acknowledgments

This port builds on the work of the original emulator and Retro-Go authors:

- **Greg Stanton** — Creator of the original **ProSystem** Atari 7800 emulator
- **Brian Deuel** & **gdement** — ProSystem 1.3e updates and RIOT/controller improvements
- **Ron Fries** — **TiaSound** and **PokeySound** audio engines
- **libretro contributors** — Maintenance of `prosystem-libretro` and the Atari 7800 game database
- **ducalex** & contributors — The **Retro-Go** ESP32 firmware platform

## License

The ProSystem emulator core is licensed under the **GNU General Public License v2 (GPLv2)**. See [components/prosystem/License.txt](components/prosystem/License.txt) for details.
