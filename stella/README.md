# StellaDS for Retro-Go

An Atari 2600 VCS emulator for the **Retro-Go** ecosystem, targeting ESP32, ESP32-S3, and ESP32-P4 handhelds.

Built on Dave Bernazzani's optimised **StellaDS** core, this port delivers smooth **60 FPS (NTSC) / 50 FPS (PAL)** Atari 2600 emulation across supported Retro-Go devices.

## Features

* **Full Speed:** Smooth 60 FPS (NTSC) / 50 FPS (PAL) with automatic region detection and double-buffered rendering.
* **Accurate Audio:** Native 31.4 kHz TIA audio pacing tuned for handheld speakers.
* **Automatic Controller Support:** Automatically adapts controls per game for Left/Right Joysticks, Paddles, Driving Controllers (*Indy 500*), and 2-button Genesis/Booster Grip games.
* **Retro-Go Integration:** Full support for the Retro-Go game menu, save states, screenshots, cold resume, SaveKey EEPROM saves, and native display scaling/filtering.
* **ZIP Support:** Load `.a26` / `.bin` ROMs directly from compressed `.zip` files.

## Emulator Options

Open the **Options** menu in-game to adjust Stella-specific settings (saved automatically):

* **P1 Difficulty:** Toggle Player 1 difficulty between **B (Novice)** and **A (Pro)**.
* **TV Type:** Toggle the Atari 2600 **Color / B&W** console switch (used for grayscale mode on early titles and as an in-game map/status switch on select games).
* **Palette:** Switch live between **DS** (bright LCD-tuned default), **Stella**, and **Z26** colour palettes.
* **Frame Blending:** Smooths 30 Hz sprite flicker on LCD screens (**Auto** enables it only for games that flicker, **Off**, or **On**).

## Controls

* **D-Pad:** Joystick / Paddle Left-Right / Driving Wheel
* **Button A / B:** Fire Button *(2-button games map **A** to Fire 1 and **B** to Fire 2)*
* **Select:** Console Select
* **Start:** Console Reset
* **Menu Button:** Retro-Go Game Menu (Save/Load State, Reset, Exit)
* **Option Button:** Retro-Go Options Menu (Scaling, Filtering, Emulator Options)

## Credits & Thanks

* **The Stella Team:** For the original Stella emulator core, the foundation of Atari 2600 emulation.
* **Dave Bernazzani ([wavemotion-dave](https://github.com/wavemotion-dave)):** For **StellaDS**, whose optimisations and compatibility work make full-speed Atari 2600 emulation possible on microcontroller handhelds.
* **The Retro-Go Team:** For the Retro-Go firmware platform and hardware abstraction layer.
