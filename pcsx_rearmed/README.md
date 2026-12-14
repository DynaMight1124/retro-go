# PCSX-ReARMed for Retro-Go

A PlayStation emulator port for Retro-Go handhelds, based on PCSX-ReARMed.
The ESP32-P4 version uses dynamic recompilation and can run both 2D and 3D
games. Performance and compatibility vary by game; full-speed emulation is
not guaranteed.

## Hardware support

- **ESP32-P4:** the primary supported platform. RV32Rec from pcsx-esp32 is
  the default CPU core. Emulator Options also offers Lightrec, which uses
  GNU Lightning with an RV32 backend. Both cores use
  the optimized UNAI renderer with RV32 row routines and P4 vector kernels.
- **ESP32-S3:** uses the software MIPS interpreter automatically. It has been
  tested to compile and boot games, but performance is generally too low for
  practical gameplay.


## Features

- Software GPU rendering at the game's original resolution, without enhanced
  2x rendering. Output larger than 320x240 is reduced to fit the port's display
  surface; Retro-Go handles display scaling and aspect ratio.
- NTSC and PAL games, with emulation pacing based on the detected video rate.
- Built-in HLE BIOS; no external BIOS file is required.
- Sound support, with Fast and Accurate settings.
- Retro-Go save states, cold resume, reset, and screenshots.
- A shared 128 KiB memory card in slot 1, used by all games.
- Standard digital PlayStation controls and Retro-Go menus.

## Build

Run these commands from the Retro-Go repository root with the ESP-IDF
environment configured. Substitute the target name for your device.

Build the P4 application:

```bash
python rg_tool.py --target gb300-p4 build pcsx_rearmed
```

Build the S3 application:

```bash
python rg_tool.py --target crokpocket build pcsx_rearmed
```

To package the launcher and emulator into an image:

```bash
python rg_tool.py --target gb300-p4 build-img launcher pcsx_rearmed
```

Use Retro-Go's normal flashing workflow for the resulting firmware. An
application-only build is useful when building or updating the launcher
separately.

## Games and storage

Place games in `roms/psx/` on the SD card and launch them from Retro-Go's
Playstation list. The current launcher lists these formats:

- **CHD (`.chd`):** compressed disc images; the main format used for hardware
  testing.
- **BIN/CUE (`.cue`):** select the CUE sheet in the launcher. Keep all
  referenced BIN files with it, using the names listed in the sheet.
  The emulator keeps the data file open and opens split audio files on demand.
- **PBP (`.pbp`):** compressed PlayStation disc images supported by the core.
  Compatibility testing is less extensive than for CHD.

The frontend does not currently provide a disc-swap menu or M3U playlist
support. Multi-disc games requiring a disc change are therefore not fully
supported.

Use complete, valid disc images when investigating compatibility problems.
Modified or "slim" images with video or audio removed can behave differently
from the original game.

### BIOS

All supported targets currently boot using the built-in HLE BIOS. External
BIOS files are ignored, and there is no BIOS selection option. HLE
compatibility varies by game.

The real-BIOS lookup code is retained in `main/main.c` behind the disabled
`PCSX_REAL_BIOS_ENABLED` guard for development. It uses `RG_BASE_PATH_BIOS`
(`retro-go/bios/` on the SD card). Real BIOS operation is not a supported user
mode in the current build.

### Memory card and save states

The emulator creates a formatted slot-1 card if it does not already exist:

```text
retro-go/saves/psx/pcsx-card1.mcd
```

Every game uses this same card, like sharing one physical PlayStation memory
card. It has 15 usable blocks in total. Slot 2 is disabled. Back up the card
before replacing or deleting it, and avoid powering off while a game saves.

In-game memory-card saves are separate from Retro-Go save states. Use the
Retro-Go menu for save/load and save-and-continue operations. Save states are
not guaranteed to remain compatible across emulator builds or CPU-core
changes; memory-card saves are preferable for long-term progress.

Unreadable or incomplete memory-card images are disabled with an error
message instead of being overwritten. Restore storage access and relaunch
before saving again. Save-state loading validates the complete file before
applying it; real-BIOS states cannot be loaded in this HLE-only build. Loading
temporarily needs roughly 4 MiB of free PSRAM and fails safely if unavailable.

## Emulator options

Options are saved between launches.

| Option | Default | Behavior |
| --- | --- | --- |
| Sound | On | Stereo output runs asynchronously. Off skips mixing and CD audio decoding to reduce CPU load. |
| Sound quality | Fast | Fast disables SPU interpolation and reverb. Accurate enables them at a higher CPU cost. Output remains 44.1 kHz stereo. |
| CPU cycle multiplier | 2.0 | Selectable from 2.0 to 4.0 in 0.5 steps. Higher values underclock the emulated CPU. |
| CPU core (next launch) | RV32Rec | P4 only. Selects Lightrec or RV32Rec. Restart the game to apply it. |
| Frameskip (next launch) | Auto | Auto spaces skips according to sustained load and skips less when the game produces fewer frames. Off disables skipping. Skip 1 and Skip 2 skip up to one or two renders per rendered update. Each mode keeps the same emulation tick target. |

The P4 uses threaded GPU rendering with Exact shading. Start with **2.0** for RV32Rec.
Higher multipliers can help some games, but 4.0 can cause incorrect scenery
textures and fewer displayed frames in Ridge Racer, and vehicle physics
problems in Carmageddon. Lightrec uses a fixed two cycles per instruction
for compiled code.

RV32Rec falls back to the interpreter if its startup self-test fails. Hold
**SELECT while launching** to restore Lightrec if an RV32 selection prevents
you from reaching the menu.

## Controls

| Retro-Go input | PlayStation input |
| --- | --- |
| D-pad | D-pad |
| A / B | Circle / Cross |
| X / Y | Triangle / Square |
| L / R | L1 / R1 |
| START / SELECT | Start / Select |
| MENU | Retro-Go game menu |
| OPTION | Retro-Go options menu |

The current mapping does not expose L2/R2 or analog-stick controls. Games
requiring those inputs may need additional frontend support.

## Performance and limitations

Performance depends on the game's CPU, geometry, GPU, and audio workload.
Turning sound off and increasing the CPU cycle multiplier can help, but the
multiplier may affect game behavior. Frameskip reduces rendered frames while
the emulator continues advancing; a high reported total frame rate does not
necessarily mean that the same number of distinct frames reaches the screen.

Expect slowdowns in demanding 3D scenes and uneven audio when emulation cannot
keep up. 


## Credits and license

Thanks to the PCSX and PCSX-ReARMed contributors, including notaz, the
Lightrec and GNU Lightning projects, and the Retro-Go contributors.

RV32Rec and the P4 UNAI optimizations come from Midworld Kim's
pcsx-esp32 port. Original port additions are GPL-3.0-or-later. See
[COPYING.rv32rec](components/pcsx_rearmed/COPYING.rv32rec) and the
individual source notices.

For the PCSX-ReARMed core, see
[COPYING](components/pcsx_rearmed/COPYING). Bundled dependencies retain their
own licenses and copyright notices.
