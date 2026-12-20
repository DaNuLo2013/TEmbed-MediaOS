import os
import sys
import subprocess
from pathlib import Path

try:
    import imageio_ffmpeg
    FFMPEG_BIN = imageio_ffmpeg.get_ffmpeg_exe()
except ImportError:
    FFMPEG_BIN = "ffmpeg"

VIDEO_EXTS = {".mp4", ".mkv", ".avi", ".mov", ".webm", ".gif"}
AUDIO_EXTS = {".mp3", ".wav", ".ogg", ".flac", ".m4a"}

def convert_file(src_path: Path, out_videos: Path, out_music: Path):
    ext = src_path.suffix.lower()
    stem = src_path.stem

    if ext in VIDEO_EXTS:
        mjpeg_out = out_videos / f"{stem}.mjpeg"
        mp3_out = out_videos / f"{stem}.mp3"

        print(f"[VIDEO/GIF] Converting {src_path.name} -> {mjpeg_out.name}...")
        cmd_vid = [
            FFMPEG_BIN, "-y", "-i", str(src_path),
            "-vf", "scale=320:170:force_original_aspect_ratio=decrease,pad=320:170:(ow-iw)/2:(oh-ih)/2:black,fps=20",
            "-q:v", "7",
            "-an",
            str(mjpeg_out)
        ]
        subprocess.run(cmd_vid, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        if ext != ".gif":
            print(f"[AUDIO TRACK] Extracting {mp3_out.name}...")
            cmd_aud = [
                FFMPEG_BIN, "-y", "-i", str(src_path),
                "-vn", "-acodec", "libmp3lame", "-ar", "44100", "-ac", "1", "-b:a", "128k",
                str(mp3_out)
            ]
            subprocess.run(cmd_aud, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    elif ext in AUDIO_EXTS:
        mp3_out = out_music / f"{stem}.mp3"
        print(f"[MUSIC] Converting {src_path.name} -> {mp3_out.name}...")
        cmd_mus = [
            FFMPEG_BIN, "-y", "-i", str(src_path),
            "-vn", "-acodec", "libmp3lame", "-ar", "44100", "-ac", "2", "-b:a", "192k",
            str(mp3_out)
        ]
        subprocess.run(cmd_mus, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def main():
    base_dir = Path(__file__).parent
    out_videos = base_dir / "SD_CARD_TEMPLATE" / "videos"
    out_music = base_dir / "SD_CARD_TEMPLATE" / "music"
    out_videos.mkdir(parents=True, exist_ok=True)
    out_music.mkdir(parents=True, exist_ok=True)

    targets = [Path(arg) for arg in sys.argv[1:]]
    if not targets:
        input_dir = base_dir / "INPUT_MEDIA"
        input_dir.mkdir(exist_ok=True)
        targets = list(input_dir.iterdir())
        if not targets:
            print("Put your .mp4 / .gif / .mp3 files into INPUT_MEDIA folder and run again!")
            input("Press Enter to exit...")
            return

    for t in targets:
        if t.is_file():
            convert_file(t, out_videos, out_music)

    print("\nDone! Copy contents of SD_CARD_TEMPLATE to your SD card.")
    input("Press Enter to exit...")

if __name__ == "__main__":
    main()
