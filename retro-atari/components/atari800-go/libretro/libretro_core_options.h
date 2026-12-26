#ifndef LIBRETRO_CORE_OPTIONS_H__
#define LIBRETRO_CORE_OPTIONS_H__

#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <retro_inline.h>

#ifndef HAVE_NO_LANGEXTRA
#include "libretro_core_options_intl.h"
#endif

/*
 ********************************
 * VERSION: 1.0
 ********************************
 *
 * - 1.0: First commit.  Support for cor options v2 interfaec.
 *        - libretro_core_options_intl.h includes BOM and utf-8
 *          fix for MSVC 2010-2013
 *        - Contains HAVE_NO_LANGEXTRA flag to disable translations
 *          on platforms/compilers without BOM support
 *        - Uses core options v1 interface when
 *          RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION is >= 1
 *          (previously required RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION == 1)
 *        - Support for generation of core options v0 retro_core_option_value
 *          arrays containing options with a single value
 */

#ifdef __cplusplus
extern "C" {
#endif

/*
 ********************************
 * Core Option Definitions
 ********************************
*/

/* RETRO_LANGUAGE_ENGLISH */

/* Default language:
 * - All other languages must include the same keys and values
 * - Will be used as a fallback in the event that frontend language
 *   is not available
 * - Will be used as a fallback for any missing entries in
 *   frontend language definition */

//struct retro_core_option_v2_category option_cats_us[] = {
//   { NULL, NULL, NULL },
//};

#define RANGE_1 \
   { \
      {"-1.00", NULL}, \
      {"-0.98", NULL}, \
      {"-0.96", NULL}, \
      {"-0.94", NULL}, \
      {"-0.92", NULL}, \
      {"-0.90", NULL}, \
      {"-0.88", NULL}, \
      {"-0.86", NULL}, \
      {"-0.84", NULL}, \
      {"-0.82", NULL}, \
      {"-0.80", NULL}, \
      {"-0.78", NULL}, \
      {"-0.76", NULL}, \
      {"-0.74", NULL}, \
      {"-0.72", NULL}, \
      {"-0.70", NULL}, \
      {"-0.68", NULL}, \
      {"-0.66", NULL}, \
      {"-0.64", NULL}, \
      {"-0.62", NULL}, \
      {"-0.60", NULL}, \
      {"-0.58", NULL}, \
      {"-0.56", NULL}, \
      {"-0.54", NULL}, \
      {"-0.52", NULL}, \
      {"-0.50", NULL}, \
      {"-0.48", NULL}, \
      {"-0.46", NULL}, \
      {"-0.44", NULL}, \
      {"-0.42", NULL}, \
      {"-0.40", NULL}, \
      {"-0.38", NULL}, \
      {"-0.36", NULL}, \
      {"-0.34", NULL}, \
      {"-0.32", NULL}, \
      {"-0.30", NULL}, \
      {"-0.28", NULL}, \
      {"-0.26", NULL}, \
      {"-0.24", NULL}, \
      {"-0.22", NULL}, \
      {"-0.20", NULL}, \
      {"-0.18", NULL}, \
      {"-0.16", NULL}, \
      {"-0.14", NULL}, \
      {"-0.12", NULL}, \
      {"-0.10", NULL}, \
      {"-0.08", NULL}, \
      {"-0.06", NULL}, \
      {"-0.04", NULL}, \
      {"-0.02", NULL}, \
      {"0.00", "0.00 (Default)"}, \
      {"0.02", NULL}, \
      {"0.04", NULL}, \
      {"0.06", NULL}, \
      {"0.08", NULL}, \
      {"0.10", NULL}, \
      {"0.12", NULL}, \
      {"0.14", NULL}, \
      {"0.16", NULL}, \
      {"0.18", NULL}, \
      {"0.20", NULL}, \
      {"0.22", NULL}, \
      {"0.24", NULL}, \
      {"0.26", NULL}, \
      {"0.28", NULL}, \
      {"0.30", NULL}, \
      {"0.32", NULL}, \
      {"0.34", NULL}, \
      {"0.36", NULL}, \
      {"0.38", NULL}, \
      {"0.40", NULL}, \
      {"0.42", NULL}, \
      {"0.44", NULL}, \
      {"0.46", NULL}, \
      {"0.48", NULL}, \
      {"0.50", NULL}, \
      {"0.52", NULL}, \
      {"0.54", NULL}, \
      {"0.56", NULL}, \
      {"0.58", NULL}, \
      {"0.60", NULL}, \
      {"0.62", NULL}, \
      {"0.64", NULL}, \
      {"0.66", NULL}, \
      {"0.68", NULL}, \
      {"0.70", NULL}, \
      {"0.72", NULL}, \
      {"0.74", NULL}, \
      {"0.76", NULL}, \
      {"0.78", NULL}, \
      {"0.80", NULL}, \
      {"0.82", NULL}, \
      {"0.84", NULL}, \
      {"0.86", NULL}, \
      {"0.88", NULL}, \
      {"0.90", NULL}, \
      {"0.92", NULL}, \
      {"0.94", NULL}, \
      {"0.96", NULL}, \
      {"0.98", NULL}, \
      {"1.00", NULL}, \
      { NULL, NULL }, \
   }


#define RANGE_2 \
   { \
      {"-2.00", NULL}, \
      {"-1.96", NULL}, \
      {"-1.92", NULL}, \
      {"-1.88", NULL}, \
      {"-1.84", NULL}, \
      {"-1.80", NULL}, \
      {"-1.76", NULL}, \
      {"-1.72", NULL}, \
      {"-1.68", NULL}, \
      {"-1.64", NULL}, \
      {"-1.60", NULL}, \
      {"-1.56", NULL}, \
      {"-1.52", NULL}, \
      {"-1.48", NULL}, \
      {"-1.44", NULL}, \
      {"-1.40", NULL}, \
      {"-1.36", NULL}, \
      {"-1.32", NULL}, \
      {"-1.28", NULL}, \
      {"-1.24", NULL}, \
      {"-1.20", NULL}, \
      {"-1.16", NULL}, \
      {"-1.12", NULL}, \
      {"-1.08", NULL}, \
      {"-1.04", NULL}, \
      {"-1.00", NULL}, \
      {"-0.96", NULL}, \
      {"-0.92", NULL}, \
      {"-0.88", NULL}, \
      {"-0.84", NULL}, \
      {"-0.80", NULL}, \
      {"-0.76", NULL}, \
      {"-0.72", NULL}, \
      {"-0.68", NULL}, \
      {"-0.64", NULL}, \
      {"-0.60", NULL}, \
      {"-0.56", NULL}, \
      {"-0.52", NULL}, \
      {"-0.48", NULL}, \
      {"-0.44", NULL}, \
      {"-0.40", NULL}, \
      {"-0.36", NULL}, \
      {"-0.32", NULL}, \
      {"-0.28", NULL}, \
      {"-0.24", NULL}, \
      {"-0.20", NULL}, \
      {"-0.16", NULL}, \
      {"-0.12", NULL}, \
      {"-0.08", NULL}, \
      {"-0.04", NULL}, \
      {"0.00", "0.00 (Default)"}, \
      {"0.04", NULL}, \
      {"0.08", NULL}, \
      {"0.12", NULL}, \
      {"0.16", NULL}, \
      {"0.20", NULL}, \
      {"0.24", NULL}, \
      {"0.28", NULL}, \
      {"0.32", NULL}, \
      {"0.36", NULL}, \
      {"0.40", NULL}, \
      {"0.44", NULL}, \
      {"0.48", NULL}, \
      {"0.52", NULL}, \
      {"0.56", NULL}, \
      {"0.60", NULL}, \
      {"0.64", NULL}, \
      {"0.68", NULL}, \
      {"0.72", NULL}, \
      {"0.76", NULL}, \
      {"0.80", NULL}, \
      {"0.84", NULL}, \
      {"0.88", NULL}, \
      {"0.92", NULL}, \
      {"0.96", NULL}, \
      {"1.00", NULL}, \
      {"1.04", NULL}, \
      {"1.08", NULL}, \
      {"1.12", NULL}, \
      {"1.16", NULL}, \
      {"1.20", NULL}, \
      {"1.24", NULL}, \
      {"1.28", NULL}, \
      {"1.32", NULL}, \
      {"1.36", NULL}, \
      {"1.40", NULL}, \
      {"1.44", NULL}, \
      {"1.48", NULL}, \
      {"1.52", NULL}, \
      {"1.56", NULL}, \
      {"1.60", NULL}, \
      {"1.64", NULL}, \
      {"1.68", NULL}, \
      {"1.72", NULL}, \
      {"1.76", NULL}, \
      {"1.80", NULL}, \
      {"1.84", NULL}, \
      {"1.88", NULL}, \
      {"1.92", NULL}, \
      {"1.96", NULL}, \
      {"2.00", NULL}, \
      { NULL, NULL }, \
   }

#define RANGE_GAMMA \
   { \
      {"1.00", NULL}, \
      {"1.02", NULL}, \
      {"1.04", NULL}, \
      {"1.06", NULL}, \
      {"1.08", NULL}, \
      {"1.10", NULL}, \
      {"1.12", NULL}, \
      {"1.14", NULL}, \
      {"1.16", NULL}, \
      {"1.18", NULL}, \
      {"1.20", NULL}, \
      {"1.22", NULL}, \
      {"1.24", NULL}, \
      {"1.26", NULL}, \
      {"1.28", NULL}, \
      {"1.30", NULL}, \
      {"1.32", NULL}, \
      {"1.34", NULL}, \
      {"1.36", NULL}, \
      {"1.38", NULL}, \
      {"1.40", NULL}, \
      {"1.42", NULL}, \
      {"1.44", NULL}, \
      {"1.46", NULL}, \
      {"1.48", NULL}, \
      {"1.50", NULL}, \
      {"1.52", NULL}, \
      {"1.54", NULL}, \
      {"1.56", NULL}, \
      {"1.58", NULL}, \
      {"1.60", NULL}, \
      {"1.62", NULL}, \
      {"1.64", NULL}, \
      {"1.66", NULL}, \
      {"1.68", NULL}, \
      {"1.70", NULL}, \
      {"1.72", NULL}, \
      {"1.74", NULL}, \
      {"1.76", NULL}, \
      {"1.78", NULL}, \
      {"1.80", NULL}, \
      {"1.82", NULL}, \
      {"1.84", NULL}, \
      {"1.86", NULL}, \
      {"1.88", NULL}, \
      {"1.90", NULL}, \
      {"1.92", NULL}, \
      {"1.94", NULL}, \
      {"1.96", NULL}, \
      {"1.98", NULL}, \
      {"2.00", NULL}, \
      {"2.02", NULL}, \
      {"2.04", NULL}, \
      {"2.06", NULL}, \
      {"2.08", NULL}, \
      {"2.10", NULL}, \
      {"2.12", NULL}, \
      {"2.14", NULL}, \
      {"2.16", NULL}, \
      {"2.18", NULL}, \
      {"2.20", NULL}, \
      {"2.22", NULL}, \
      {"2.24", NULL}, \
      {"2.26", NULL}, \
      {"2.28", NULL}, \
      {"2.30", NULL}, \
      {"2.32", NULL}, \
      {"2.34", NULL}, \
      {"2.35", "2.35 (Default)"}, \
      {"2.36", NULL}, \
      {"2.38", NULL}, \
      {"2.40", NULL}, \
      {"2.42", NULL}, \
      {"2.44", NULL}, \
      {"2.46", NULL}, \
      {"2.48", NULL}, \
      {"2.50", NULL}, \
      {"2.52", NULL}, \
      {"2.54", NULL}, \
      {"2.56", NULL}, \
      {"2.58", NULL}, \
      {"2.60", NULL}, \
      {"2.62", NULL}, \
      {"2.64", NULL}, \
      {"2.66", NULL}, \
      {"2.68", NULL}, \
      {"2.70", NULL}, \
      {"2.72", NULL}, \
      {"2.74", NULL}, \
      {"2.76", NULL}, \
      {"2.78", NULL}, \
      {"2.80", NULL}, \
      {"2.82", NULL}, \
      {"2.84", NULL}, \
      {"2.86", NULL}, \
      {"2.88", NULL}, \
      {"2.90", NULL}, \
      {"2.92", NULL}, \
      {"2.94", NULL}, \
      {"2.96", NULL}, \
      {"2.98", NULL}, \
      {"3.00", NULL}, \
      {"3.02", NULL}, \
      {"3.04", NULL}, \
      {"3.06", NULL}, \
      {"3.08", NULL}, \
      {"3.10", NULL}, \
      {"3.12", NULL}, \
      {"3.14", NULL}, \
      {"3.16", NULL}, \
      {"3.18", NULL}, \
      {"3.20", NULL}, \
      {"3.22", NULL}, \
      {"3.24", NULL}, \
      {"3.26", NULL}, \
      {"3.28", NULL}, \
      {"3.30", NULL}, \
      {"3.32", NULL}, \
      {"3.34", NULL}, \
      {"3.36", NULL}, \
      {"3.38", NULL}, \
      {"3.40", NULL}, \
      {"3.42", NULL}, \
      {"3.44", NULL}, \
      {"3.46", NULL}, \
      {"3.48", NULL}, \
      {"3.50", NULL}, \
      { NULL, NULL }, \
   }

struct retro_core_option_v2_category option_cats_us[] = {
   {
      "system",
      "System",
      "Emulated machine and hardware: Atari system model, OS and BASIC ROMs, RAM expansions, and add-on hardware.  Most take effect after a restart."
   },
   {
      "video",
      "Video",
      "Configure video standard (NTSC/PAL).  Enable Hi-res artifacting and set artifacting mode.  Set internal resolution"
   },
   {
      "input",
      "Input",
      "Configure 5200 Digital and Analog Joystick sensitivity and Analog deadzone.  Activate Swap, Dual Joysticks or Joy 2B+. Activate Paddle mode and set Paddle speed.  Set retroarch keyboard type."
   },
   {
      "media",
      "Media",
      "Disk, tape and cartridge loading behaviour: SIO acceleration, cassette boot, binary-load speed, cartridge autodetect, and host P:/R: device redirection."
   },
   {
      "osd",
      "On-Screen Display",
      "On-screen indicators drawn over the emulation: emulation speed, disk/tape activity, sector/block counter, and 1200XL LEDs."
   },
   { NULL, NULL, NULL },
};

struct retro_core_option_v2_definition option_defs_us[] = {
   {
      "atari800_ntscpal",
      "Video Standard",
      NULL,
      "Select whether emulated system is NTSC (60hz) or PAL (50hz).  Auto picks PAL for a TOSEC dump tagged (PAL), and NTSC otherwise.",
      NULL,
      "video",
      {
         { "auto", "Auto" },
         { "NTSC", NULL },
         { "PAL",  NULL },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_artifacting_mode",
      "Hi-Res Artifacting Mode",
      NULL,
      "Set Hi-Res Artifacting mode used.  Typically dependant on the actual emulated system.  Pick the color combination that pleases you.",
      NULL,
      "video",
      {
         { "none", "None "},
         { "blue/brown 1", NULL },
         { "blue/brown 2",  NULL },
         { "GTIA",  NULL },
         { "CTIA",  NULL },
         { NULL, NULL },
      },
      "none"
   },
   {
      "atari800_artifacting_type",
      "NTSC Artifacting Type",
      NULL,
      "How Hi-Res Artifacting is emulated on NTSC systems: atari800's old or new emulation. New shows what games hide in hi-res colour the way the hardware does: with Old, Pac-Man shows HIGH SCORE at boot.",
      NULL,
      "video",
      {
         { "old", "Old" },
         { "new", "New" },
         { NULL, NULL },
      },
      "old"
   },
   {
      "atari800_resolution",
      "Internal resolution",
      NULL,
      "Set emulated systems internal resolution.",
      NULL,
      "video",
      {
         { "336x240", NULL },
         { "320x240",  NULL },
         { "384x240",  NULL },
         { "384x272",  NULL },
         { "384x288",  NULL },
         { "400x300",  NULL },
         { NULL, NULL },
      },
      "336x240"
   },
   {
      "color_hue",
      "Color tint/hue",
      NULL,
      "Set emulated color tint between -1.0 and 1.0",
      NULL,
      "video",
      RANGE_1,
      "0.00"
   },
   {
      "color_saturation",
      "Color saturation",
      NULL,
      "Set emulated color saturation between -1.0 and 1.0.",
      NULL,
      "video",
      RANGE_1,
      "0.00"
   },
   {
      "color_contrast",
      "Color contrast",
      NULL,
      "Set emulated color contrast between -2.0 and 2.0.",
      NULL,
      "video",
      RANGE_2,
      "0.00"
   },
   {
      "color_brightness",
      "Color brightness",
      NULL,
      "Set emulated color brightness between -2.0 and 2.0.",
      NULL,
      "video",
      RANGE_2,
      "0.00"
   },
   {
      "color_gamma",
      "Color gamma",
      NULL,
      "Set emulated color gamma between 1.0 and 3.5.",
      NULL,
      "video",
      RANGE_GAMMA,
      "2.35"
   },
   {
      "color_delay",
      "GTIA delay (colorburst phase)",
      NULL,
      "Adjust the GTIA colorburst phase / hue-spread of the generated palette (10-50 degrees). 'Default' keeps the palette's built-in value (26.8 for NTSC, 23.2 for PAL).",
      NULL,
      "video",
      {
         { "default", "Default" },
         { "10.00", NULL },
         { "10.50", NULL },
         { "11.00", NULL },
         { "11.50", NULL },
         { "12.00", NULL },
         { "12.50", NULL },
         { "13.00", NULL },
         { "13.50", NULL },
         { "14.00", NULL },
         { "14.50", NULL },
         { "15.00", NULL },
         { "15.50", NULL },
         { "16.00", NULL },
         { "16.50", NULL },
         { "17.00", NULL },
         { "17.50", NULL },
         { "18.00", NULL },
         { "18.50", NULL },
         { "19.00", NULL },
         { "19.50", NULL },
         { "20.00", NULL },
         { "20.50", NULL },
         { "21.00", NULL },
         { "21.50", NULL },
         { "22.00", NULL },
         { "22.50", NULL },
         { "23.00", NULL },
         { "23.50", NULL },
         { "24.00", NULL },
         { "24.50", NULL },
         { "25.00", NULL },
         { "25.50", NULL },
         { "26.00", NULL },
         { "26.50", NULL },
         { "27.00", NULL },
         { "27.50", NULL },
         { "28.00", NULL },
         { "28.50", NULL },
         { "29.00", NULL },
         { "29.50", NULL },
         { "30.00", NULL },
         { "30.50", NULL },
         { "31.00", NULL },
         { "31.50", NULL },
         { "32.00", NULL },
         { "32.50", NULL },
         { "33.00", NULL },
         { "33.50", NULL },
         { "34.00", NULL },
         { "34.50", NULL },
         { "35.00", NULL },
         { "35.50", NULL },
         { "36.00", NULL },
         { "36.50", NULL },
         { "37.00", NULL },
         { "37.50", NULL },
         { "38.00", NULL },
         { "38.50", NULL },
         { "39.00", NULL },
         { "39.50", NULL },
         { "40.00", NULL },
         { "40.50", NULL },
         { "41.00", NULL },
         { "41.50", NULL },
         { "42.00", NULL },
         { "42.50", NULL },
         { "43.00", NULL },
         { "43.50", NULL },
         { "44.00", NULL },
         { "44.50", NULL },
         { "45.00", NULL },
         { "45.50", NULL },
         { "46.00", NULL },
         { "46.50", NULL },
         { "47.00", NULL },
         { "47.50", NULL },
         { "48.00", NULL },
         { "48.50", NULL },
         { "49.00", NULL },
         { "49.50", NULL },
         { "50.00", NULL },
         { NULL, NULL },
      },
      "default"
   },
   {
      "external_palette",
      "External Palette",
      NULL,
      "Use one of the default External Palettes. If this option is selected, it will override any External Palette configured in the Legacy CFG file.",
      NULL,
      "video",
      {
         { "none", NULL },
         { "default",  "Default" },
         { "gray",  "Gray" },
         { "jakub",  "Jakub" },
         { "real",  "Real" },
         { "xformer",  "Xformer" },
         { NULL, NULL },
      },
      "none"
   },
   {
      "atari800_5200_key_y",
      "5200 Keypad: Y Button",
      NULL,
      "The 5200 controller key the RetroPad's Y button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "hash"
   },
   {
      "atari800_5200_key_x",
      "5200 Keypad: X Button",
      NULL,
      "The 5200 controller key the RetroPad's X button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "asterisk"
   },
   {
      "atari800_5200_key_select",
      "5200 Keypad: Select Button",
      NULL,
      "The 5200 controller key the RetroPad's Select button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "pause"
   },
   {
      "atari800_5200_key_l",
      "5200 Keypad: L Button",
      NULL,
      "The 5200 controller key the RetroPad's L button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "0"
   },
   {
      "atari800_5200_key_r",
      "5200 Keypad: R Button",
      NULL,
      "The 5200 controller key the RetroPad's R button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "1"
   },
   {
      "atari800_5200_key_l2",
      "5200 Keypad: L2 Button",
      NULL,
      "The 5200 controller key the RetroPad's L2 button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "2"
   },
   {
      "atari800_5200_key_r2",
      "5200 Keypad: R2 Button",
      NULL,
      "The 5200 controller key the RetroPad's R2 button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "3"
   },
   {
      "atari800_5200_key_l3",
      "5200 Keypad: L3 Button",
      NULL,
      "The 5200 controller key the RetroPad's L3 button presses, with the Atari 5200 Joystick device. The keypad's other keys are on the keyboard (0-9, # or =, * or keypad *) and the virtual keyboard.",
      NULL,
      "input",
      {
         { "0", "0" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" },
         { "5", "5" }, { "6", "6" }, { "7", "7" }, { "8", "8" }, { "9", "9" },
         { "asterisk", "*" }, { "hash", "#" }, { "pause", "Pause" }, { "reset", "Reset" },
         { "none", "None" },
         { NULL, NULL },
      },
      "7"
   },
   {
      "atari800_opt2",
      "Controller Hacks",
      NULL,
      "Apply gamepad input hacks required for specific games. 'Dual Stick' maps Player 2's joystick to the right analog stick of Player 1's RetroPad, enabling dual stick control in 'Robotron 2084' and 'Space Dungeon'. 'Swap Ports' maps Player 1 to port 2 and Player 2 to port 1 of the emulated console, correcting the swapped inputs of 'Wizard of Wor', 'Apple Panic' and a few other games. 'Joy 2B+' enables multibutton joysticks support.",
      NULL,
      "input",
      {
         { "none", NULL },
         { "enabled",  "Dual Stick" },
         { "Swap Ports",  "Swap Ports" },
         { "Joy 2B+",  "Joy 2B+" },
         { NULL, NULL },
      },
      "none"
   },
   {
      "paddle_active",
      "Activate Paddle Mode",
      NULL,
      "Use analog stick and digital pad to control paddle games.  Dual Stick and Swap Ports will be de-activated if this is enabled",
      NULL,
      "input",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "paddle_movement_speed",
      "Paddle Movement Speed",
      NULL,
      "Determines how fast the paddle will move.",
      NULL,
      "input",
      {
         { "1", NULL },
         { "2", NULL },
         { "3", NULL },
         { "4", NULL },
         { "5", NULL },
         { "6", NULL },
         { "7", NULL },
         { "8", NULL },
         { "9", NULL },
         { NULL, NULL },
      },
      "3"
   },
   {
      "pot_digital_sensitivity",
      "Digital Joystick Sensitivity",
      NULL,
      "Set the effective range of the emulated analog joystick when using the gamepad's digital D-Pad for movement. Lower values equate to slower speeds.  Also can be used to make games like Centipede, Kaboom, Missile Command, Pengo, Realsports Tennis, Pole Position, Xari Arena and Super Breakout more playable.",
      NULL,
      "input",
      {
         { "5",    "5%" },
         { "10",   "10%" },
         { "15",   "15%" },
         { "20",   "20%" },
         { "25",   "25%" },
         { "30",   "30%" },
         { "35",   "35%" },
         { "40",   "40%" },
         { "45",   "45%" },
         { "50",   "50%" },
         { "55",   "55%" },
         { "60",   "60%" },
         { "65",   "65%" },
         { "70",   "70%" },
         { "75",   "75%" },
         { "80",   "80%" },
         { "85",   "85%" },
         { "90",   "90%" },
         { "95",   "95%" },
         { "100",  "100%" },
         { NULL, NULL },
      },
      "100"
   },
   {
      "pot_analog_sensitivity",
      "Analog Joystick Sensitivity",
      NULL,
      "Set the effective range of the emulated analog joystick when using the gamepad's left analog stick for movement. Lower values equate to slower speeds.  Also can be used to make games like Centipede, Kaboom, Missile Command, Pengo, Realsports Tennis, Pole Position, Xari Arena and Super Breakout more playable.",
      NULL,
      "input",
      {
         { "5",    "5%" },
         { "10",   "10%" },
         { "15",   "15%" },
         { "20",   "20%" },
         { "25",   "25%" },
         { "30",   "30%" },
         { "35",   "35%" },
         { "40",   "40%" },
         { "45",   "45%" },
         { "50",   "50%" },
         { "55",   "55%" },
         { "60",   "60%" },
         { "65",   "65%" },
         { "70",   "70%" },
         { "75",   "75%" },
         { "80",   "80%" },
         { "85",   "85%" },
         { "90",   "90%" },
         { "95",   "95%" },
         { "100",  "100%" },
         { NULL, NULL },
      },
      "100"
   },
   {
      "pot_analog_response",
      "Analog Joystick Response",
      NULL,
      "How the emulated 5200 joystick follows the left analog stick. 'Linear': in proportion to stick movement. 'Quadratic': finer control for small movements, with the same full range.",
      NULL,
      "input",
      {
         { "linear",    "Linear" },
         { "quadratic", "Quadratic" },
         { NULL, NULL },
      },
      "linear"
   },
   {
      "pot_analog_deadzone",
      "Analog Joystick Deadzone",
      NULL,
      "Set the deadzone of the gamepad's analog sticks. Use this to eliminate controller drift.",
      NULL,
      "input",
      {
         { "0",  "0%" },
         { "3",  "3%" },
         { "5",  "5%" },
         { "7",  "7%" },
         { "10", "10%" },
         { "13", "13%" },
         { "15", "15%" },
         { "17", "17%" },
         { "20", "20%" },
         { "23", "23%" },
         { "25", "25%" },
         { "27", "27%" },
         { "30", "30%" },
         { NULL, NULL },
      },
      "15"
   },
   {
      "atari800_keyboard",
      "Retroarch Keyboard type",
      NULL,
      "Set whether keyboard is polled or used callback.",
      NULL,
      "input",
      {
         { "poll", NULL },
         { "callback",  NULL },
         { NULL, NULL },
      },
      "poll"
   },
   {
      "atarixegs_keyboard_detached",
      "Atari XEGS keyboard",
      NULL,
      "Set whether the Atari XEGS keyboard is attached or detached. If 'Internal BASIC' is enabled and the keyboard is attached, it will boot to BASIC. If 'Internal BASIC' is enabled and the keyboard is detached it will boot to the in-built game (Missile Command). If 'Internal BASIC' is disabled, it will boot to the Self Test screen.",
      NULL,
      "input",
      {
         { "attached", NULL },
         { "detached",  NULL },
         { NULL, NULL },
      },
      "attached"
   },
   {
      "atari800_vkbd_enabled",
      "Virtual keyboard",
      NULL,
      "Show or hide the on-screen virtual keyboard overlay. It can also be toggled in-game with the mapped controller button (L3 for the Atari joystick, R3 for the 5200). To toggle it with a keyboard key, bind that key to the 'L3' RetroPad button in Settings > Input > Port 1 Controls.",
      NULL,
      "input",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "keyboard_defines",
      "Atari Keyboard Defines",
      NULL,
      "Joystick and Console Key mappings for\n\"Atari Keyboard\".\n \n Joystick \"Keyboard Numpad 8, 2, 4 & 6\".\n \n5200 analog joystick. Left analog stick or \"Keyboard Numpad 8, 2, 4 & 6\".\n \nFire 1 \"Right CTRL\". Fire 2 \"Right ALT\".\n \n5200 *  \"Keyboard Numpad * \". # \"Keyboard =\"\n \n5200 Keypad 0-9 \"Keyboard 0-9\".\nPause \"P\", Reset \"R\".\n \n'Console' keys Option \"F2\", Select \"F3\",\nStart \"F4\".\n \nController 1 only.",
      NULL,
      "input",
      {
         { "informational", NULL },
         { NULL, NULL },
      },
      "informational"
   },
   {
      "atari800_system",
      "Atari System",
      NULL,
      "Select system emulated.  Atari 5200 for Atari 5200 console games.  400/800 (OS B) for <48K games or ones that require OS/B.  800XL (64K) works for most content.  130XE (128K), Modern XL/XE(320K Compy Shop),  Modern XL/XE(576K), Modern XL/XE(1088K) for content that needs more than 64K.  Atari XE Game System for the Atari XE Game System or XEGS console games.  Auto picks 400/800 (OS B) for a TOSEC dump tagged [OSb], and 800XL (64K) otherwise.",
      NULL,
      "system",
      {
         { "auto", "Auto" },
         { "400/800 (OS B)", "Atari 400/800 (OS B)" },
         { "800XL (64K)", "Atari 800XL (64K)" },
         { "130XE (128K)", "Atari 130XE (128K)" },
         { "Modern XL/XE(320K CS)", "Modern Atari XL/XE(320K Compy Shop)" },
         { "Modern XL/XE(576K)", "Modern Atari XL/XE(576K)" },
         { "Modern XL/XE(1088K)", "Modern Atari XL/XE(1088K)" },
         { "XEGS", "Atari XE Game System"},
         { "5200", "Atari 5200 Super System" },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_internalbasic",
      "Internal BASIC (hold OPTION on boot) (Restart)",
      NULL,
      "Enable for content that needs Atari BASIC in order to run.  A proper ROM file (ATARIBAS.ROM) is needed.  Auto enables it for a TOSEC dump tagged [BASIC].",
      NULL,
      "system",
      {
         { "auto", "Auto" },
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_os_800",
      "400/800 OS ROM (Restart)",
      NULL,
      "Select the operating-system ROM revision used by the Atari 400/800. 'Auto' picks a revision automatically. 'AltirraOS' uses the bundled open-source replacement ROM (no original ROM required). Other revisions require the matching ROM file in the system directory.",
      NULL,
      "system",
      {
         { "auto",       "Auto" },
         { "Rev. A NTSC", NULL },
         { "Rev. A PAL",  NULL },
         { "Rev. B NTSC", NULL },
         { "AltirraOS",   "AltirraOS (built-in)" },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_os_xl",
      "XL/XE OS ROM (Restart)",
      NULL,
      "Select the operating-system ROM revision used by the Atari XL/XE/XEGS. 'Auto' picks a revision automatically. 'AltirraOS' uses the bundled open-source replacement ROM (no original ROM required). Other revisions require the matching ROM file in the system directory.",
      NULL,
      "system",
      {
         { "auto",        "Auto" },
         { "AA00 Rev. 10", NULL },
         { "AA01 Rev. 11", NULL },
         { "BB00 Rev. 1",  NULL },
         { "BB01 Rev. 2",  NULL },
         { "BB02 Rev. 3",  NULL },
         { "BB02 Rev. 3 Ver. 4", NULL },
         { "CC01 Rev. 4",  NULL },
         { "BB01 Rev. 3",  NULL },
         { "BB01 Rev. 4",  NULL },
         { "BB01 Rev. 59", NULL },
         { "BB01 Rev. 59 alt.", NULL },
         { "AltirraOS",    "AltirraOS (built-in)" },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_os_5200",
      "5200 BIOS ROM (Restart)",
      NULL,
      "Select the BIOS ROM revision used by the Atari 5200. 'Auto' picks a revision automatically. 'AltirraOS' uses the bundled open-source replacement ROM (no original ROM required). Other revisions require the matching ROM file in the system directory.",
      NULL,
      "system",
      {
         { "auto",     "Auto" },
         { "Original", NULL },
         { "Rev. A",   NULL },
         { "AltirraOS", "AltirraOS (built-in)" },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_basic_version",
      "BASIC ROM (Restart)",
      NULL,
      "Select the Atari BASIC ROM revision. 'Auto' picks a revision automatically. 'Altirra BASIC' uses the bundled open-source replacement (no original ROM required). Other revisions require the matching ROM file in the system directory.",
      NULL,
      "system",
      {
         { "auto",   "Auto" },
         { "Rev. A", NULL },
         { "Rev. B", NULL },
         { "Rev. C", NULL },
         { "Altirra BASIC", "Altirra BASIC (built-in)" },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_mosaic",
      "Mosaic RAM Expansion (Restart)",
      NULL,
      "Emulate the Mosaic RAM expansion (Atari 400/800 only). Adds RAM-select boards mapped at $4000-$7FFF. Mutually exclusive with the Axlon expansion.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "16 KB",  "16 KB (1 board)" },
         { "80 KB",  "80 KB (2 boards)" },
         { "144 KB", "144 KB (3 boards)" },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_axlon",
      "Axlon RAM Expansion (Restart)",
      NULL,
      "Emulate the Axlon 128K-compatible bank-switched RAM expansion (Atari 400/800 only). Mutually exclusive with the Mosaic expansion.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "128 KB", NULL },
         { "256 KB", NULL },
         { "512 KB", NULL },
         { "1 MB",   NULL },
         { "2 MB",   NULL },
         { "4 MB",   NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_axlon_shadow",
      "Axlon $0F Bank Shadow (Restart)",
      NULL,
      "The real Axlon board mirrored its bank-select register at $0FC0-$0FFF; some compatibles did not. Enable for full Axlon compatibility.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_mapram",
      "MapRAM (Restart)",
      NULL,
      "Enable MapRAM RAM-under-ROM mapping (Atari XL/XE only), mirroring the OS ROM into RAM for a small speed-up used by some enhanced systems.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_autofire",
      "Joystick Autofire",
      NULL,
      "Autofire mode for all joystick ports.  Fire: autofire while the fire button is held.  Always: continuous autofire without holding the button.",
      NULL,
      "input",
      {
         { "disabled", NULL },
         { "fire",     "While fire held" },
         { "always",   "Continuous" },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_show_speed",
      "Show Atari Speed %",
      NULL,
      "Overlay the emulation speed as a percentage on screen.",
      NULL,
      "osd",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_show_diskled",
      "Show Disk/Tape Activity",
      NULL,
      "Overlay a disk-drive / tape activity indicator on screen.",
      NULL,
      "osd",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "enabled"
   },
   {
      "atari800_show_sector",
      "Show Sector/Block Counter",
      NULL,
      "Overlay the current disk sector / tape block number on screen.",
      NULL,
      "osd",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_show_1200leds",
      "Show 1200XL LEDs",
      NULL,
      "Overlay the two 1200XL keyboard LEDs on screen (Atari 1200XL only).",
      NULL,
      "osd",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "enabled"
   },
   {
      "atari800_xep80",
      "XEP80 80-Column Display (Restart)",
      NULL,
      "Emulate the XEP80 80-column display interface on the chosen joystick port.  Requires the XEP80 charset ROM.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "port 1",   "Port 1" },
         { "port 2",   "Port 2" },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_rtime",
      "R-Time 8 Clock (Restart)",
      NULL,
      "Emulate the ICD R-Time 8 real-time clock cartridge.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "enabled"
   },
   {
      "atari800_pdevice",
      "P: Device / Printer (Restart)",
      NULL,
      "Enable the P: printer device SIO patch.",
      NULL,
      "media",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "enabled"
   },
   {
      "atari800_rdevice",
      "R: Device / Serial (Restart)",
      NULL,
      "Enable the R: serial device SIO patch (Atari 850 emulation / Coder's Cable).",
      NULL,
      "media",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_slowxex",
      "Slow DOS Binary Loading",
      NULL,
      "Load DOS binary (.xex) files at the slower, more accurate original speed instead of instantly.",
      NULL,
      "media",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_sioaccel",
      "SIO Acceleration",
      NULL,
      "This enables ALL SIO acceleration.  Enabled improves loading speed for Disk and Cassette images.  Disable only for protected disk (.ATX) and protected cassette images.  Reboot required if change made while loading a cassette image.",
      NULL,
      "media",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "enabled"
   },
   {
      "atari800_cassboot",
      "Boot from Cassette (Reboot)",
      NULL,
      "Forces emulated system to boot from autoboot cassette images by holding down the \"START\" key on boot.  Auto enables it for .cas images.",
      NULL,
      "media",
      {
         { "auto", "Auto" },
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "auto"
   },
   {
      "atari800_pokey_stereo",
      "Stereo POKEY (Restart)",
      NULL,
      "Emulates the Atari Stereo Sound Mod (second POKEY chip at $D210-$D21F on 800/XL/XE). Stock 800/XL/XE has only one POKEY -- leave this disabled for authentic behavior. Some games (Bounty Bob Strikes Back, Road Race) use POKEY register mirroring tricks that lock up or lose audio when stereo is enabled. The Atari 5200 always uses mono regardless of this setting.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   {
      "atari800_cfg",
      "Uses the Atari800 legacy configuration file",
      NULL,
      "If the Atari800 legacy configuration file, .atari800.cfg, is found, it will be loaded, and if not found, a new will be created.",
      NULL,
      "system",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },
   /* Detection should be enabled always because now all file extensions are covered in update_variables
   {
      "atari800_opt1",
      "Autodetect Atari Cartridge Type (Restart)",
      NULL,
      "Emulator will auto detect Atari cartridge based on checksum. (requires good ROM dumps).",
      NULL,
      "media",
      {
         { "disabled", NULL },
         { "enabled",  NULL },
         { NULL, NULL },
      },
      "disabled"
   },*/
   /* Not sure if I want to implement this.  Only helps a small handful of games ( Kaboom, Super Breakout and Star Wars The Arcade Game
   {
      "pot_analog_center",
      "Analog Joystick/Paddle Center",
      NULL,
      "Set the value for emulated analog joystick or paddle center.  Use this to properly center player for some games like Kaboom, Starwars or Super Breakout.  Default is 114",
      NULL,
      "input",
      {
         { "80", NULL },
         { "82", NULL },
         { "84", NULL },
         { "86", NULL },
         { "88", NULL },
         { "90", NULL },
         { "92", NULL },
         { "94", NULL },
         { "96", NULL },
         { "98", NULL },
         { "100", NULL },
         { "102", NULL },
         { "104", NULL },
         { "106", NULL },
         { "108", NULL },
         { "110", NULL },
         { "112", NULL },
         { "114", NULL },
         { "116", NULL },
         { "118", NULL },
         { "120", NULL },
         { "122", NULL },
         { "124", NULL },
         { "126", NULL },
         { "128", NULL },
         { "130", NULL },
         { "132", NULL },
         { "134", NULL },
         { "136", NULL },
         { "130", NULL },
         { "140", NULL },
         { "142", NULL },
         { "144", NULL },
         { "146", NULL },
         { "148", NULL },
         { "150", NULL },
         { NULL, NULL },
      },
      "114"
   }, */
   { NULL, NULL, NULL, NULL, NULL, NULL, {{0}}, NULL },
};

struct retro_core_options_v2 options_us = {
   option_cats_us,
   option_defs_us
};

/*
 ********************************
 * Language Mapping
 ********************************
*/

#ifndef HAVE_NO_LANGEXTRA
struct retro_core_options_v2 *options_intl[RETRO_LANGUAGE_LAST] = {
   &options_us, /* RETRO_LANGUAGE_ENGLISH */
   NULL,        /* RETRO_LANGUAGE_JAPANESE */
   NULL,        /* RETRO_LANGUAGE_FRENCH */
   NULL,        /* RETRO_LANGUAGE_SPANISH */
   NULL,        /* RETRO_LANGUAGE_GERMAN */
   NULL,        /* RETRO_LANGUAGE_ITALIAN */
   NULL,        /* RETRO_LANGUAGE_DUTCH */
   NULL,        /* RETRO_LANGUAGE_PORTUGUESE_BRAZIL */
   NULL,        /* RETRO_LANGUAGE_PORTUGUESE_PORTUGAL */
   NULL,        /* RETRO_LANGUAGE_RUSSIAN */
   NULL,        /* RETRO_LANGUAGE_KOREAN */
   NULL,        /* RETRO_LANGUAGE_CHINESE_TRADITIONAL */
   NULL,        /* RETRO_LANGUAGE_CHINESE_SIMPLIFIED */
   NULL,        /* RETRO_LANGUAGE_ESPERANTO */
   NULL,        /* RETRO_LANGUAGE_POLISH */
   NULL,        /* RETRO_LANGUAGE_VIETNAMESE */
   NULL,        /* RETRO_LANGUAGE_ARABIC */
   NULL,        /* RETRO_LANGUAGE_GREEK */
   NULL,        /* RETRO_LANGUAGE_TURKISH */
   NULL,        /* RETRO_LANGUAGE_SLOVAK */
   NULL,        /* RETRO_LANGUAGE_PERSIAN */
   NULL,        /* RETRO_LANGUAGE_HEBREW */
   NULL,        /* RETRO_LANGUAGE_ASTURIAN */
   NULL,        /* RETRO_LANGUAGE_FINNISH */
};
#endif

/*
 ********************************
 * Functions
 ********************************
*/

/* Handles configuration/setting of core options.
 * Should be called as early as possible - ideally inside
 * retro_set_environment(), and no later than retro_load_game()
 * > We place the function body in the header to avoid the
 *   necessity of adding more .c files (i.e. want this to
 *   be as painless as possible for core devs)
 */

static INLINE void libretro_set_core_options(retro_environment_t environ_cb,
      bool *categories_supported)
{
   unsigned version  = 0;
#ifndef HAVE_NO_LANGEXTRA
   unsigned language = 0;
#endif

   if (!environ_cb || !categories_supported)
      return;

   *categories_supported = false;

   if (!environ_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version))
      version = 0;

   if (version >= 2)
   {
#ifndef HAVE_NO_LANGEXTRA
      struct retro_core_options_v2_intl core_options_intl;

      core_options_intl.us    = &options_us;
      core_options_intl.local = NULL;

      if (environ_cb(RETRO_ENVIRONMENT_GET_LANGUAGE, &language) &&
          (language < RETRO_LANGUAGE_LAST) && (language != RETRO_LANGUAGE_ENGLISH))
         core_options_intl.local = options_intl[language];

      *categories_supported = environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL,
            &core_options_intl);
#else
      *categories_supported = environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2,
            &options_us);
#endif
   }
   else
   {
      size_t i, j;
      size_t option_index              = 0;
      size_t num_options               = 0;
      struct retro_core_option_definition
            *option_v1_defs_us         = NULL;
#ifndef HAVE_NO_LANGEXTRA
      size_t num_options_intl          = 0;
      struct retro_core_option_v2_definition
            *option_defs_intl          = NULL;
      struct retro_core_option_definition
            *option_v1_defs_intl       = NULL;
      struct retro_core_options_intl
            core_options_v1_intl;
#endif
      struct retro_variable *variables = NULL;
      char **values_buf                = NULL;

      /* Determine total number of options */
      while (true)
      {
         if (option_defs_us[num_options].key)
            num_options++;
         else
            break;
      }

      if (version >= 1)
      {
         /* Allocate US array */
         option_v1_defs_us = (struct retro_core_option_definition *)
               calloc(num_options + 1, sizeof(struct retro_core_option_definition));

         /* Copy parameters from option_defs_us array */
         for (i = 0; i < num_options; i++)
         {
            struct retro_core_option_v2_definition *option_def_us = &option_defs_us[i];
            struct retro_core_option_value *option_values         = option_def_us->values;
            struct retro_core_option_definition *option_v1_def_us = &option_v1_defs_us[i];
            struct retro_core_option_value *option_v1_values      = option_v1_def_us->values;

            option_v1_def_us->key           = option_def_us->key;
            option_v1_def_us->desc          = option_def_us->desc;
            option_v1_def_us->info          = option_def_us->info;
            option_v1_def_us->default_value = option_def_us->default_value;

            /* Values must be copied individually... */
            while (option_values->value)
            {
               option_v1_values->value = option_values->value;
               option_v1_values->label = option_values->label;

               option_values++;
               option_v1_values++;
            }
         }

#ifndef HAVE_NO_LANGEXTRA
         if (environ_cb(RETRO_ENVIRONMENT_GET_LANGUAGE, &language) &&
             (language < RETRO_LANGUAGE_LAST) && (language != RETRO_LANGUAGE_ENGLISH) &&
             options_intl[language])
            option_defs_intl = options_intl[language]->definitions;

         if (option_defs_intl)
         {
            /* Determine number of intl options */
            while (true)
            {
               if (option_defs_intl[num_options_intl].key)
                  num_options_intl++;
               else
                  break;
            }

            /* Allocate intl array */
            option_v1_defs_intl = (struct retro_core_option_definition *)
                  calloc(num_options_intl + 1, sizeof(struct retro_core_option_definition));

            /* Copy parameters from option_defs_intl array */
            for (i = 0; i < num_options_intl; i++)
            {
               struct retro_core_option_v2_definition *option_def_intl = &option_defs_intl[i];
               struct retro_core_option_value *option_values           = option_def_intl->values;
               struct retro_core_option_definition *option_v1_def_intl = &option_v1_defs_intl[i];
               struct retro_core_option_value *option_v1_values        = option_v1_def_intl->values;

               option_v1_def_intl->key           = option_def_intl->key;
               option_v1_def_intl->desc          = option_def_intl->desc;
               option_v1_def_intl->info          = option_def_intl->info;
               option_v1_def_intl->default_value = option_def_intl->default_value;

               /* Values must be copied individually... */
               while (option_values->value)
               {
                  option_v1_values->value = option_values->value;
                  option_v1_values->label = option_values->label;

                  option_values++;
                  option_v1_values++;
               }
            }
         }

         core_options_v1_intl.us    = option_v1_defs_us;
         core_options_v1_intl.local = option_v1_defs_intl;

         environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL, &core_options_v1_intl);
#else
         environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS, option_v1_defs_us);
#endif
      }
      else
      {
         /* Allocate arrays */
         variables  = (struct retro_variable *)calloc(num_options + 1,
               sizeof(struct retro_variable));
         values_buf = (char **)calloc(num_options, sizeof(char *));

         if (!variables || !values_buf)
            goto error;

         /* Copy parameters from option_defs_us array */
         for (i = 0; i < num_options; i++)
         {
            const char *key                        = option_defs_us[i].key;
            const char *desc                       = option_defs_us[i].desc;
            const char *default_value              = option_defs_us[i].default_value;
            struct retro_core_option_value *values = option_defs_us[i].values;
            size_t buf_len                         = 3;
            size_t default_index                   = 0;

            values_buf[i] = NULL;

            if (desc)
            {
               size_t num_values = 0;

               /* Determine number of values */
               while (true)
               {
                  if (values[num_values].value)
                  {
                     /* Check if this is the default value */
                     if (default_value)
                        if (strcmp(values[num_values].value, default_value) == 0)
                           default_index = num_values;

                     buf_len += strlen(values[num_values].value);
                     num_values++;
                  }
                  else
                     break;
               }

               /* Build values string */
               if (num_values > 0)
               {
                  buf_len += num_values - 1;
                  buf_len += strlen(desc);

                  values_buf[i] = (char *)calloc(buf_len, sizeof(char));
                  if (!values_buf[i])
                     goto error;

                  strcpy(values_buf[i], desc);
                  strcat(values_buf[i], "; ");

                  /* Default value goes first */
                  strcat(values_buf[i], values[default_index].value);

                  /* Add remaining values */
                  for (j = 0; j < num_values; j++)
                  {
                     if (j != default_index)
                     {
                        strcat(values_buf[i], "|");
                        strcat(values_buf[i], values[j].value);
                     }
                  }
               }
            }

            variables[option_index].key   = key;
            variables[option_index].value = values_buf[i];
            option_index++;
         }

         /* Set variables */
         environ_cb(RETRO_ENVIRONMENT_SET_VARIABLES, variables);
      }

error:
      /* Clean up */

      if (option_v1_defs_us)
      {
         free(option_v1_defs_us);
         option_v1_defs_us = NULL;
      }

#ifndef HAVE_NO_LANGEXTRA
      if (option_v1_defs_intl)
      {
         free(option_v1_defs_intl);
         option_v1_defs_intl = NULL;
      }
#endif

      if (values_buf)
      {
         for (i = 0; i < num_options; i++)
         {
            if (values_buf[i])
            {
               free(values_buf[i]);
               values_buf[i] = NULL;
            }
         }

         free(values_buf);
         values_buf = NULL;
      }

      if (variables)
      {
         free(variables);
         variables = NULL;
      }
   }
}

#ifdef __cplusplus
}
#endif

#endif
