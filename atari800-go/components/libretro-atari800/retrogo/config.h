/* Retro-Go configuration for Atari800 core */
#ifndef RETROGO_ATARI800_CONFIG_H_
#define RETROGO_ATARI800_CONFIG_H_

#define PACKAGE_NAME "Atari800"
#define PACKAGE_VERSION "7.3.0"
#define PACKAGE_STRING "Atari800 7.3.0"
#define PACKAGE_TARNAME "atari800"
#define PACKAGE_BUGREPORT ""
#define PACKAGE_URL ""

/* Memory & CPU optimizations for ESP32 */
#define PAGED_ATTRIB 1
/* Disable NEW_CYCLE_EXACT on ESP32: saves 118KB DRAM (cycle_map tables) and
   reduces 6502/ANTIC I-cache pressure on the 32KB flash cache. */
/* #undef NEW_CYCLE_EXACT */

/* Built-in Altirra OS/5200/BASIC ROMs (no external BIOS required) */
#define EMUOS_ALTIRRA 1

/* Sound: classic Ron Fries pokeysnd with cycle-synchronized updates */
#define SOUND 1
#define SOUND_THIN_API 1
#define SYNCHRONIZED_SOUND 1
/* Keep mono POKEY synthesis (duplicated to stereo in Retro-Go adapter) */
/* #undef STEREO_SOUND */
/* #undef CONSOLE_SOUND */

/* Platform hooks */
#define SUPPORTS_PLATFORM_PALETTEUPDATE 1
#define SUPPORTS_PLATFORM_SLEEP 1
#define SUPPORTS_PLATFORM_TIME 1

/* Standard C / POSIX headers available in ESP-IDF newlib */
#define STDC_HEADERS 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_UNISTD_H 1
#define HAVE_DIRENT_H 1
#define HAVE_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define TIME_WITH_SYS_TIME 1

/* Standard C / POSIX functions available in ESP-IDF newlib */
#define HAVE_FLOOR 1
#define HAVE_MODF 1
#define HAVE_MEMMOVE 1
#define HAVE_MEMSET 1
#define HAVE_SNPRINTF 1
#define HAVE_VPRINTF 1
#define HAVE_VSNPRINTF 1
#define HAVE_STRCASECMP 1
#define HAVE_STRCHR 1
#define HAVE_STRDUP 1
#define HAVE_STRERROR 1
#define HAVE_STRNCPY 1
#define HAVE_STRRCHR 1
#define HAVE_STRSTR 1
#define HAVE_STRTOL 1
#define HAVE_STAT 1
#define HAVE_FSTAT 1
#define HAVE_OPENDIR 1
#define HAVE_RENAME 1
#define HAVE_REWIND 1
#define HAVE_RMDIR 1
#define HAVE_MKDIR 1
#define HAVE_UNLINK 1
#define HAVE_FFLUSH 1
#define HAVE_TIME 1
#define HAVE_LOCALTIME 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_FSEEKO 1
#define HAVE_GETCWD 1

#define RETSIGTYPE void

/* Endianness: ESP32 / ESP32-S3 / ESP32-P4 are all little-endian */
/* #undef WORDS_BIGENDIAN */
/* #undef WORDS_UNALIGNED_OK */

#ifndef __cplusplus
#define inline __inline__
#endif

#endif /* RETROGO_ATARI800_CONFIG_H_ */
