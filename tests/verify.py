"""End-to-end MP4, timing and shared-stream checks on generated test media only."""
import argparse
import hashlib
import os
import re
from fractions import Fraction
from pathlib import Path
import subprocess

import av
import numpy as np


def inspect(path, mode):
    assert path.is_file() and path.stat().st_size > 0, path
    with av.open(str(path)) as c:
        v = c.streams.video[0]
        assert (v.codec_context.name, v.width, v.height) == ("h264", 1920, 1080)
        assert v.average_rate == v.base_rate == Fraction(60, 1)
        assert not v.codec_context.has_b_frames
        assert len(c.streams.audio) == int(mode != "mute")
        video_count = v.frames
        frames = []
        keys = []
        prev = None
        distinct = 0
        for n, frame in enumerate(c.decode(video=0)):
            assert frame.pts * frame.time_base == Fraction(n, 60)
            if frame.key_frame:
                keys.append(n)
            plane = frame.planes[0]
            y = np.frombuffer(plane, dtype="u1").reshape(-1, plane.line_size)
            if not n and mode != "stress":
                # Non-black source on the left lets us check the 96 px pillarbox.
                assert abs(int(y[20, 140]) - 235) < 10
                assert abs(int(y[20, 40]) - (235 if mode == "crop" else 16)) < 10
            row = y[540, :1920].astype("i2")
            if prev is None or np.abs(row - prev).max() > 7:
                distinct += 1
            prev = row
            frames.append(frame.pts)
        assert video_count == len(frames) and keys[0] == 0
        assert max(y - x for x, y in zip(keys, keys[1:] + [video_count])) <= 60
        if mode == "still":
            assert distinct == 1, distinct
        else:
            assert distinct / video_count > 0.97, (path, distinct, video_count)
        if mode != "mute":
            a = c.streams.audio[0]
            assert a.codec_context.name == "aac" and a.rate == 48000 and a.channels == 2
            delta = abs(v.duration * v.time_base - a.duration * a.time_base)
            assert delta <= Fraction(1024, 48000), float(delta)
        if video_count > 120:
            c.seek(1_500_000)
            first = next(c.decode(video=0))
            assert first.key_frame and 0.49 < float(first.time) <= 1.5
    if mode != "mute":
        with av.open(str(path)) as c:
            sound = []
            for i, audio in enumerate(c.decode(audio=0)):
                assert audio.pts * audio.time_base == Fraction(i * 1024, 48000)
                sound.append(audio.to_ndarray()[0])
            samples = np.concatenate(sound)
            spectrum = abs(np.fft.rfft(samples))
            peak = np.argmax(spectrum) * 48000 / samples.size
            assert abs(peak - 1000) < 2, peak
    with av.open(str(path)) as c:
        packets = [hashlib.sha256(bytes(p)).digest() for p in c.demux(video=0) if p.size]
    assert len(packets) == video_count
    print(f"  {path.name} | {video_count} frames, {len(keys)} IDR, {distinct} changing rows")
    return packets


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--build", type=Path, default=Path(os.environ["TEMP"]) / "LightRecBuild")
    p.add_argument("--mode", choices=["pattern", "still", "crop", "mute", "stress"], default="pattern")
    p.add_argument("--seconds", type=int, default=33)
    p.add_argument("--ring", type=int, default=30)
    args = p.parse_args()
    assert args.seconds >= args.ring >= 2
    out = subprocess.run(
        [str(args.build / "engine_test.exe"), args.mode, str(args.seconds), str(args.ring)],
        text=True, encoding="utf-8", cwd=args.build, capture_output=True, timeout=args.seconds + 30,
    )
    print(out.stdout, end="")
    if out.returncode:
        raise RuntimeError(out.stderr)
    assert "write=0B" in out.stdout, "unexpected writes during memory-only replay"
    saved = [Path(s) for s in re.findall(r"^saved .+? ([A-Za-z]:\\.+?\.mp4)$", out.stdout, re.M)]
    assert len(saved) == 4, saved
    results = [inspect(path, args.mode) for path in saved]
    clip, simultaneous, record, shutdown = results
    for packets in (clip, simultaneous):
        assert 60 * args.ring <= len(packets) < 60 * (args.ring + 1)
    common = [k for k in range(80, min(len(simultaneous), len(record)) + 1)
              if simultaneous[-k:] == record[:k]]
    assert common, "replay and recording must share the same encoded bytes"
    assert len(shutdown) >= 60
    assert all(not Path(str(path) + ".part").exists() for path in saved)
    print(f"PASS {args.mode} | {max(common)} matching packets during combined recording and replay")


if __name__ == "__main__":
    main()
