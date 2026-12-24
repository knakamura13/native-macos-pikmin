"""Proof that the core hides, mutes and isolates, on a small SDL program (core/guard_test.c).

prove() runs before the first game launch with a new core or a new SDL2 dylib. No game is started until it
passed once; the result is kept next to the core.
"""
import ctypes
import json
import pathlib
import re
import subprocess
import time

from .game import Crash, GameProcess, Screen, SetupError, Trip, home
from .pictures import read_raw, write_png


def front_pid():
    """Process id of the application that has the keyboard."""
    try:
        name = subprocess.run(["/usr/bin/lsappinfo", "front"], capture_output=True, text=True, timeout=10).stdout.strip()
        info = subprocess.run(["/usr/bin/lsappinfo", "info", "-only", "pid", name], capture_output=True, text=True, timeout=10).stdout
        return int(re.search(r"pid\W+(\d+)", info).group(1))
    except (OSError, subprocess.TimeoutExpired, AttributeError, ValueError):
        return None


class _Point(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double)]


def mouse_position():
    cg = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
    cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    cg.CGEventCreate.restype = ctypes.c_void_p
    cg.CGEventCreate.argtypes = [ctypes.c_void_p]
    cg.CGEventGetLocation.restype = _Point
    cg.CGEventGetLocation.argtypes = [ctypes.c_void_p]
    cf.CFRelease.argtypes = [ctypes.c_void_p]
    event = cg.CGEventCreate(None)
    point = cg.CGEventGetLocation(event)
    cf.CFRelease(event)
    return point.x, point.y


def _launch(core, folder, name, env=None):
    run_dir = (folder / name).resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    return GameProcess(core.parent / "guard_test", core, run_dir, run_dir, env=dict(env or {}, PLAYTEST_SPEED="2"), wall_limit=60)


def _expect_trip(core, folder, name, wanted, env=None, fault=None):
    game = _launch(core, folder, name, env)
    try:
        for i in range(120):
            game.next_frame()
            if fault and i == 10:
                game.send("fault " + fault)
        return "%s did not trip" % wanted
    except Trip as trip:
        return None if trip.failsafe == wanted else "%s tripped instead of %s" % (trip.failsafe, wanted)
    except Crash as crash:
        return "%s, expected %s" % (crash, wanted)
    finally:
        game.stop()


def check_guards(core, folder):
    """Runs all proofs and returns [(name, problem or None, detail)]."""
    results, screen = [], Screen()

    def note(name, problem, detail=""):
        results.append((name, problem, detail))

    refused = subprocess.run([str(core.parent / "guard_test")], capture_output=True, text=True, timeout=60)
    note("test program refuses to run without the core", None if refused.returncode == 1 and "refusing" in refused.stderr else "it ran", "")
    if results[-1][1]:
        return results

    others = screen.windows()
    note("window server query sees other windows", None if others else "it sees none, so it proves nothing", "%d windows on screen" % len(others))

    game = _launch(core, folder, "hidden")
    pid, frames, fronts, seen = game.process.pid, 0, set(), []
    try:
        for i in range(240):
            game.next_frame()
            frames += 1
            if screen.shows(pid):
                seen.append(i)
            if i % 60 == 5:
                fronts.add(front_pid())
            if i == 30:
                game.send("pad 0 1 32767 0 0 0 0 0")
            if i == 40:
                game.send("pad 0 0 0 0 0 0 0 0")
                game.send("key 40 1")
            if i == 44:
                game.send("key 40 0")
                game.send("mouse 320 180 1")
            if i == 48:
                game.send("mouse 320 180 0")
            if i == 100:
                game.send("shot 1 960 %s" % (game.run_dir / "guard.raw"))
        mouse = mouse_position()
        game.wait_for(game.shots, 1)
        game.quit()
    except (Trip, Crash) as problem:
        note("hidden run", str(problem) + "\n" + "\n".join(game.log_lines[-10:]))
        return results
    finally:
        game.stop()
    log = "\n".join(game.log_lines)
    note("no window on screen", "visible in frames %s" % seen[:5] if seen else None, "window server asked at every one of %d frames" % frames)
    fronts.discard(None)
    note("no focus change", "the front application is unknown" if not fronts else "the test had the focus" if pid in fronts else None,
         "front application pids %s, test pid %d" % (sorted(fronts), pid))
    note("real mouse is not moved", "the pointer is at the warp target" if (round(mouse[0]), round(mouse[1])) == (7, 7) else None, "")
    clipboard = subprocess.run(["/usr/bin/pbpaste"], capture_output=True, text=True, timeout=10).stdout
    note("real clipboard is not written", "the test text is in it" if "guard test wrote this" in clipboard else None, "")
    for name, wanted in (("message box is refused", "blocked message box: guard test"), ("no browser", "blocked opening https://example.invalid"),
                         ("no other program", "popen: refused"), ("game sees a normal window", "game sees shown=1 focus=1"),
                         ("dummy audio opens", "audio device opened"), ("one controller", "joysticks: 1"), ("button reaches the program", "button down 0"),
                         ("stick reaches the program", "stick right"), ("key reaches the program", "key down Return"),
                         ("mouse reaches the program", "mouse down 1 at 320,180")):
        note(name, None if wanted in log else "missing in the log: " + wanted)
    note("orderly quit", None if game.exit_code == 0 else "exit code %s" % game.exit_code)

    width, height, rgb = read_raw(game.run_dir / "guard.raw")
    write_png(game.run_dir / "guard.png", width, height, rgb)

    def pixel(x, y):
        at = (int(y * height) * width + int(x * width)) * 3
        return tuple(rgb[at:at + 3])

    left, right = pixel(0.1, 0.1), pixel(0.9, 0.1)
    good = left[0] > 200 and left[1] < 60 and right[1] > 200 and right[0] < 60
    note("capture shows the drawn picture", None if good else "left %s, right %s" % (left, right), "%dx%d" % (width, height))
    note("capture is at most 960 wide", None if width <= 960 else str(width))

    game = _launch(core, folder, "msaa", {"PLAYTEST_MSAA": 4, "PLAYTEST_SWAP_EVERY": 1})
    try:
        for i in range(60):
            game.next_frame()
        game.send("shot 1 960 %s" % (game.run_dir / "guard.raw"))
        shot = None
        for i in range(3):
            game.next_frame()
            shot = shot or game.shots.get(1)
        samples, problem = (game.start_info or {}).get("samples"), None
    except (Trip, Crash) as error:
        samples, shot, problem = None, None, str(error)
    finally:
        game.stop()
    if not problem and samples != 4:
        problem = "the window has %s samples" % samples
    if not problem and not (shot and shot["ok"]):
        problem = "no picture"
    if not problem:
        width, height, rgb = read_raw(game.run_dir / "guard.raw")
        left, right = pixel(0.1, 0.1), pixel(0.9, 0.1)
        good = left[0] > 200 and left[1] < 60 and right[1] > 200 and right[0] < 60
        problem = None if good else "left %s, right %s" % (left, right)
    note("capture of a window with 4 samples", problem)

    # "disk" only writes to a file, so this proof is silent even if the guard failed.
    note("F1 trips on a driver that is not dummy (disk)", _expect_trip(core, folder, "audio-disk", "F1", {"SDL_AUDIODRIVER": "disk"}))
    note("F1 trips without SDL_AUDIODRIVER", _expect_trip(core, folder, "audio-default", "F1", {"SDL_AUDIODRIVER": None}))
    note("F2 trips when AppKit is asked to show a window", _expect_trip(core, folder, "window", "F2", fault="window"))
    return results


def prove(core):
    proof = core.parent / "guards.json"
    if proof.exists():
        return
    folder = home() / "runs" / ("guards-%s" % time.strftime("%Y%m%d-%H%M%S"))
    results = check_guards(pathlib.Path(core), folder)
    failed = [(name, problem) for name, problem, _ in results if problem]
    if failed:
        raise SetupError("the core's guards failed their proof, no game will be started (%s):\n%s"
                         % (folder, "\n".join("  %s: %s" % item for item in failed)))
    proof.write_text(json.dumps({"time": time.strftime("%Y-%m-%d %H:%M:%S"), "folder": str(folder), "checks": [name for name, _, _ in results]}, indent=1))
