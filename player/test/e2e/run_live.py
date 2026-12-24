#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Live sources that change while they play (make_live_clips.sh), end to end.

amlplay with every real module on the fake hardware reads each clip from a
pipe, which cannot seek or tell its end, as a live connection. All at the same
time, about 20 seconds. Passes when the picture runs through every source and
the last one's sound is the one that is open. Exits 77 without the clips.
"""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import threading

# clip: pictures in it, how many of them may be missing (a decoder starts at a
# key frame, so a change of codec can cost one group), sound at the end
CLIPS = {
    "live_sound_appears": (600, 6, "aac-pcm"),
    "live_sound_ends": (600, 6, "aac-pcm"),
    "live_time_goes_back": (600, 6, "aac-pcm"),
    "live_other_streams_and_back": (900, 15, "aac-pcm"),
    "live_other_codec": (600, 75, "ac3-passthrough"),
    "live_other_size": (425, 6, "mp2-pcm"),
}


def run(name, args, results):
    out = pathlib.Path(args.out) / name
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    pipe = out / "live.ts"
    os.mkfifo(pipe)
    sysroot = pathlib.Path(os.environ.get("MOONFIN_SYSROOT", "/out/sysroot")) / "usr/lib"
    env = dict(os.environ, MAML_FAKE_HW="1", MAML_SYSFS_ROOT=str(out / "sysfs"), MAML_FAKE_HW_LOG=str(out / "hw.jsonl"))
    feed = subprocess.Popen(["sh", "-c", 'exec cat "$1" > "$2"', "sh", str(pathlib.Path(args.media) / f"{name}.ts"), str(pipe)],
                            stderr=subprocess.DEVNULL)
    try:
        text = subprocess.run([str(sysroot / "ld-linux-aarch64.so.1"), "--library-path", f"{sysroot}:{args.build}",
                               f"{args.build}/amlplay", str(pipe), "--seconds", "40"], env=env, timeout=60,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout.decode(errors="replace")
    except subprocess.TimeoutExpired:
        text = ""
    finally:
        feed.kill()
        feed.wait()
    (out / "log.txt").write_text(text)
    events = []
    for line in text.splitlines():
        if line.startswith("{"):
            try:
                events.append(json.loads(line))
            except ValueError:
                pass
    pictures, missing, sound = CLIPS[name]
    output = {}
    for e in events:
        if e.get("type") == "output":
            output.update(e)
    shown = output.get("frames_released") or 0  # of the whole title, over every decoder it used
    positions = [e["ms"] for e in events if e.get("type") == "position"]
    bad = []
    if shown < pictures - missing:
        bad.append(f"{shown} of {pictures} pictures shown")
    if not any(e.get("reason") == "eof" for e in events):
        bad.append("did not play to the end")
    if any(e.get("type") == "error" for e in events):
        bad.append("an error was reported")
    if output.get("audio_format") != sound:
        bad.append(f"sound {output.get('audio_format')} instead of {sound}")
    if any(b < a - 200 or b > a + 1500 for a, b in zip(positions, positions[1:])):
        bad.append(f"the position jumps: {positions}")
    results[name] = (shown, bad)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--build", required=True)
    p.add_argument("--media", required=True)
    p.add_argument("--out", required=True)
    args = p.parse_args()
    if not all((pathlib.Path(args.media) / f"{n}.ts").exists() for n in CLIPS):
        print("no clips; make them with test/e2e/make_live_clips.sh")
        return 77
    results = {}
    threads = [threading.Thread(target=run, args=(n, args, results)) for n in CLIPS]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    for n in CLIPS:
        shown, bad = results.get(n, (0, ["no result"]))
        print(f"{'FAIL' if bad else 'ok  '} {n}: {shown} pictures" + "".join(f"; {b}" for b in bad))
    return 1 if len(results) < len(CLIPS) or any(b for _, b in results.values()) else 0


sys.exit(main())
