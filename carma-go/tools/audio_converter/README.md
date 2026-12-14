# Prepare Carmageddon music

1. Install Python 3. Put `ffmpeg.exe` beside `convert.py` on Windows, or install FFmpeg on your PATH.
2. Place seven MP3s with filename prefixes `01` through `07` in the `input` folder.
3. Run `python convert.py`. It creates `output/MUSIC` and shows each track as it is converted.
4. Copy the `MUSIC` folder to your SD card beside `DATA` and `CARMA.BAT`.

The first song becomes `Track02.wav` because CD track 01 contained game data. The converter checks each WAV before publishing the set. Your source files stay in `input`.

Use `--ffmpeg "path/to/ffmpeg.exe"` to choose a particular executable, `--replace` to regenerate existing tracks, or `--pcm` for larger, uncompressed WAV files. Carma-Go plays the soundtrack on devices using the hybrid asset profile.
