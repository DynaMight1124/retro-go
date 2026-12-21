# ngp-go

A **Neo Geo Pocket** and **Neo Geo Pocket Color** emulator for [Retro-Go](https://github.com/ducalex/retro-go), based on the **RACE** emulation core.

`ngp-go` runs on ESP32, ESP32-S3, and ESP32-P4 Retro-Go handhelds with PSRAM, delivering smooth ~60 FPS gameplay with sound, cartridge Flash saves, save states, screenshots, and automatic monochrome/color detection.

---

## Features

- **Neo Geo Pocket & Neo Geo Pocket Color** support (monochrome `.ngp` titles are detected automatically)
- **Full sound emulation** (SN76489-style PSG tone/noise channels and DAC audio)
- **Cartridge Flash saves** (saved automatically to SD card, supporting single- and multi-block games)
- **Save states & screenshots** through Retro-Go's Game Menu
- **Compressed ROM support** (`.zip`)

---

## Supported ROMs

Place your ROM files in the `/roms/ngp/` folder on your SD card.

| Extension | System / Format |
| --- | --- |
| `.ngc` | Neo Geo Pocket Color ROM |
| `.ngp` | Neo Geo Pocket (monochrome) ROM |
| `.zip` | Zipped `.ngc` or `.ngp` ROM |

> **Note on 4 MB ROMs (ESP32):** Original ESP32 devices have a 4 MB PSRAM limit, so they support 1 MB and 2 MB ROMs (the vast majority of the library). 4 MB ROMs such as *Metal Slug: 2nd Mission* require an ESP32-S3 or ESP32-P4 device with 8 MB or more PSRAM.

---

## Controls

| Retro-Go Input | Neo Geo Pocket |
| --- | --- |
| D-Pad (`Up` / `Down` / `Left` / `Right`) | Directional Stick |
| `A` | `A` Button |
| `B` | `B` Button |
| `Start` or `Select` | `Option` Button |
| `Menu` | Retro-Go Game Menu (Save/Load State, Reset, Screenshot, Quit) |
| `Option` | Retro-Go Options Menu |

---

## Emulator Options

Open the Retro-Go **Options** menu while in-game to adjust `ngp-go` settings:

- **Frameskip** (`Off` / `Auto`, default: `Off`) — Renders every frame by default for the smoothest motion. Switch to `Auto` if you want Retro-Go's automatic frameskipping enabled.
- **Language** (`English` / `Japanese`, default: `English`) — Sets the virtual console language used by dual-language (En/Ja) games. Takes effect after resetting or relaunching the game.
- **Dark filter** (`Off`, `10%` – `50%`, default: `Off`) — Applies a darkening filter to mimic the appearance of the original non-backlit Neo Geo Pocket Color LCD screen.

---

## Credits & Acknowledgements

`ngp-go` is built on the work of many talented open-source emulator developers:

- **RACE** — Original Neo Geo Pocket / Color emulator by **Flavor**, **Judge**, **Koyote**, **Thor**, **Akop Karapetyan**, and the **libretro/RACE** contributors.
- **NeoPop & MAME** — Sound chip and DAC emulation originally based on **neopop_uk**'s NeoPop and MAME's SN76496 implementation.
- **CZ80** — Z80 CPU emulator by **Stéphane Dallongeville**.
- **Retro-Go** — Handheld firmware platform by **ducalex** and contributors.

## License

The RACE core is licensed under the **GNU General Public License v2 (GPL-2.0)** (see source headers for details).
