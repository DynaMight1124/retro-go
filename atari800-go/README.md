# atari800-go (Atari 5200 & Atari 800/XL/XE for Retro-Go)

**atari800-go** is an **Atari 5200 SuperSystem** emulator with bonus **Atari 800 / XL / XE** support, natively integrated into [Retro-Go](https://github.com/ducalex/retro-go) for ESP32, ESP32-S3, and ESP32-P4 handhelds.

## Features

- Full-speed **60 FPS** emulation on **ESP32**, **ESP32-S3**, and **ESP32-P4** targets
- Automatic system detection between **Atari 5200** cartridges and **Atari 800/XL/XE** software from the same ROM folder
- Built-in **AltirraOS** fallback (no BIOS required to start playing) with automatic detection of optional original Atari BIOS ROMs
- Built-in on-screen **Atari 5200 Keypad** (`0-9`, `*`, `#`) and **Atari 800/XL/XE Keyboard** (accessible via long-press **OPTION** or Emulator Options)
- **POKEY** audio engine with optional low-pass filter
- Automatic **NTSC (60 Hz)** / **PAL (50 Hz)** detection for Atari 800/XL/XE titles (with manual override)
- **128 KB (130XE)** memory configuration for Atari 800/XL/XE titles

## Setup

### 1. ROMs

Copy your games to the Atari 5200 ROM folder on your SD card (`.zip` archives are supported):

```text
/roms/a52/
```

**Supported formats:**
- **Atari 5200:** `.a52`(and `.zip`)
- **Atari 800/XL/XE:** `.atr`, `.xex`,`.car`, `.bin`, (and `.zip`)

> **Tip:** You can keep Atari 800/XL/XE games in a subfolder such as `/roms/a52/Atari800/` to keep your library organised — the emulator detects the system automatically from file headers and the cartridge database.

### 2. Optional BIOS Files

A BIOS is **not required** — AltirraOS is built in so games work out of the box.

- **Atari 5200:** Works out of the box with built-in AltirraOS; adding `5200.rom` gives you the original Atari 5200 boot logo.
- **Atari 800/XL/XE:** Adding original Atari OS ROMs (especially `ATARIXL.ROM`) is **recommended** for higher compatibility with games that rely on original Atari OS routines.

Place any optional BIOS files directly in the Retro-Go BIOS directory on your SD card:

```text
/retro-go/bios/5200.rom        # Atari 5200 BIOS
/retro-go/bios/ATARIXL.ROM     # Atari XL/XE OS (recommended for 800/XL/XE compatibility)
/retro-go/bios/ATARIOSA.ROM    # Atari 400/800 OS Rev. A (optional)
/retro-go/bios/ATARIOSB.ROM    # Atari 400/800 OS Rev. B (optional)
/retro-go/bios/ATARIBAS.ROM    # Atari BASIC (optional)
/retro-go/bios/BB01R4_OS.ROM   # Atari XEGS OS Rev. 4 (optional)
/retro-go/bios/XEGAME.ROM      # Atari XEGS built-in game (optional)
```

Files are automatically matched by CRC32 (and by filename as a fallback).

## Controls

### Atari 5200

| Handheld Button | Atari 5200 Function |
| --- | --- |
| **D-Pad** | Joystick Directions |
| **B** | Fire 1 (Bottom side button) |
| **A** | Fire 2 (Top side button) |
| **SELECT** | Pause |
| **START** (short press) | Start |
| **START** (hold ≥ 0.6s) | Reset |
| **OPTION** (short press) | Retro-Go Options & Emulator Options |
| **OPTION** (hold ≥ 0.5s) | On-screen **5200 Keypad** (`0–9`, `*`, `#`) |
| **MENU** | Retro-Go Game Menu (Save, Load, Reset, Exit) |

### Atari 800 / XL / XE

| Handheld Button | Atari 800/XL/XE Function |
| --- | --- |
| **D-Pad** | Joystick Port 1 Directions |
| **B** | Joystick Fire |
| **A** | Spacebar |
| **SELECT** | Console Select |
| **START** (short press) | Console Start |
| **START** (hold ≥ 0.6s) | Console Option |
| **OPTION** (short press) | Retro-Go Options & Emulator Options |
| **OPTION** (hold ≥ 0.5s) | On-screen **Atari Keyboard** (`0–9`, `A–Z`, Space, `.`, `<` Esc, `>` Return) |
| **MENU** | Retro-Go Game Menu (Save, Load, Reset, Exit) |

> **Tip:** Holding **OPTION** for 0.5 seconds opens the virtual keypad/keyboard directly and returns straight to gameplay as soon as you press a key.

## Emulator Options

Open **Options → Emulator Options** from the Retro-Go menu to configure Atari-specific settings:

- **5200 Keypad / Atari Keys:** Opens the on-screen keypad (5200) or keyboard (800/XL/XE).
- **TV Region** *(Atari 800/XL/XE only)*: `Auto` (detects PAL from filename tags such as `(PAL)` / `(Europe)`), `NTSC 60Hz`, or `PAL 50Hz`. *(Atari 5200 is always NTSC.)*
- **Audio LPF** (`Off` / `On`): Enables a low-pass filter to soften sharp high-frequency POKEY square waves on small handheld speakers.

## Credits & Acknowledgments

This port builds on the work of the original emulator, OS, and Retro-Go authors:

- **David Firth** & **The Atari800 Development Team** (Petr Stehlík, Piotr Fusik, Tomasz Krasuski, Perry McFarlane, and all contributors) — Creators and maintainers of the **Atari800** emulator
- **Avery Lee** — Creator of **Altirra** and the built-in **AltirraOS** ROMs
- **Ron Fries** — Original **PokeySound** audio engine
- **libretro contributors** — Maintenance of `libretro-atari800` and the Atari 5200/800 cartridge CRC database
- **ducalex** & contributors — The **Retro-Go** ESP32 firmware platform

## License

The Atari800 emulator core is licensed under the **GNU General Public License v2 (GPLv2)**. See [components/libretro-atari800/atari800/COPYING](components/libretro-atari800/atari800/COPYING) for details.
