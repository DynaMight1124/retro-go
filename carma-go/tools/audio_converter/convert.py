"""Convert the seven numbered MP3s to Frank-Carma compatible WAV tracks."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ffmpeg", help="Override the FFmpeg executable")
    parser.add_argument("--pcm", action="store_true", help="Use uncompressed 16-bit PCM instead of IMA ADPCM")
    parser.add_argument("--replace", action="store_true", help="Replace existing converted tracks")
    args = parser.parse_args()
    input_dir = ROOT / "input"
    input_dir.mkdir(exist_ok=True)
    tracks = {}
    for source in sorted(input_dir.iterdir()):
        if not source.is_file() or source.suffix.lower() != ".mp3":
            continue
        prefix = re.match(r"^(\d+)", source.stem)
        if not prefix or int(prefix[1]) in tracks:
            parser.error(f"Missing or duplicate track number in {source.name}")
        tracks[int(prefix[1])] = source
    if sorted(tracks) != list(range(1, 8)):
        parser.error(f"Put seven MP3s with filename prefixes 01 through 07 in {input_dir}")

    local_ffmpeg = ROOT / "ffmpeg.exe"
    ffmpeg = args.ffmpeg or (str(local_ffmpeg) if local_ffmpeg.is_file() else shutil.which("ffmpeg"))
    if not ffmpeg:
        parser.error("FFmpeg was not found. Put ffmpeg.exe beside convert.py, add FFmpeg to PATH, or use --ffmpeg.")

    output = ROOT / "output/MUSIC"
    output.mkdir(parents=True, exist_ok=True)
    targets = {n: output / f"Track{n + 1:02d}.wav" for n in tracks}
    if not args.replace and any(path.exists() for path in targets.values()):
        parser.error("Output tracks already exist. Use --replace to regenerate them.")
    codec = ["-c:a", "pcm_s16le"] if args.pcm else ["-c:a", "adpcm_ima_wav", "-block_size", "2048"]
    ff = [ffmpeg, "-nostdin", "-v", "error", "-xerror"]
    print(f"Using FFmpeg at {ffmpeg}", flush=True)
    try:
        with tempfile.TemporaryDirectory(dir=output) as temp:
            for n in sorted(tracks):
                path = Path(temp) / targets[n].name
                print(f"{tracks[n].name} -> {path.name}", flush=True)
                subprocess.run([*ff, "-i", tracks[n], "-map", "0:a:0", "-map_metadata", "-1",
                                "-ar", "22050", "-ac", "2", *codec, path], check=True)
                subprocess.run([*ff, "-i", path, "-f", "null", "-"], check=True)
            for target in targets.values():
                (Path(temp) / target.name).replace(target)
    except OSError as error:
        parser.exit(1, f"Conversion stopped: {error}\n")
    except subprocess.CalledProcessError as error:
        parser.exit(1, f"Conversion stopped. FFmpeg exited with status {error.returncode}.\n")
    print(f"{sum(t.stat().st_size for t in targets.values()) / 1e6:.1f} MB in {output}")


if __name__ == "__main__":
    main()
