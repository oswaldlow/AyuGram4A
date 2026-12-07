#!/usr/bin/env python3
"""Generate local, account-free decoder regression fixtures using ffmpeg."""
import pathlib
import struct
import subprocess
import sys
import wave

output = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "build-host/a22-fixtures")
output.mkdir(parents=True, exist_ok=True)
for name, codec, suffix in [("mp3", "libmp3lame", "mp3"), ("opus", "libopus", "ogg"), ("vorbis", "vorbis", "ogg")]:
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i",
                    "sine=frequency=440:duration=1:sample_rate=44100", "-ac", "2",
                    "-c:a", codec, "-strict", "-2", str(output / (name + "." + suffix))], check=True)
for bits, channels in [(1, 1), (2, 2)]:
    with wave.open(str(output / ("pcm%d.wav" % bits)), "wb") as audio:
        audio.setnchannels(channels)
        audio.setsampwidth(bits)
        audio.setframerate(16000)
        audio.writeframes(bytes([0, 128, 255, 128]) * 4000 if bits == 1 else
                          struct.pack("<hhhh", -16000, 16000, 8000, -8000) * 8000)
with wave.open(str(output / "large.wav"), "wb") as audio:
    audio.setnchannels(2)
    audio.setsampwidth(2)
    audio.setframerate(48000)
    for _ in range(145):
        audio.writeframesraw(b"\x00" * 65536)
subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i",
                "testsrc=size=16x16:rate=4:duration=1", "-pix_fmt", "rgb8",
                str(output / "animation.gif")], check=True)
