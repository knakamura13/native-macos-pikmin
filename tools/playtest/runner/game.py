"""Tools, run folder and game process: everything outside the game that a run needs.

The process is started only by this module, always with the core inserted, and always ends with the run.
"""
import ctypes
import ctypes.util
import errno
import fcntl
import hashlib
import json
import os
import pathlib
import re
import select
import shutil
import signal
import socket
import subprocess
import threading
import time

from .watchdog import HangJudge, Trip

ROOT = pathlib.Path(__file__).resolve().parent.parent          # tools/playtest
CORE = ROOT / "core"
EXIT_REASONS = {94: "setup", 95: "F2", 96: "F9", 97: "F1", 98: "runner gone", 99: "crash"}


class SetupError(Exception):
    """The run could not start. Not a statement about the game."""


class Crash(Exception):
    """The game process ended on its own."""


def home():
    """Runs, locks, fixtures and caches live here. The sweep's bin/playtest sets PLAYTEST_HOME."""
    value = os.environ.get("PLAYTEST_HOME")
    return pathlib.Path(value).resolve() if value else ROOT.parent.parent / "build" / "playtest"


def run_tool(command, **options):
    result = subprocess.run([str(c) for c in command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", **options)
    if result.returncode != 0:
        raise SetupError("%s failed (%d):\n%s" % (pathlib.Path(str(command[0])).name, result.returncode, result.stdout[-3000:]))
    return result.stdout


def file_key(*paths):
    digest = hashlib.sha256()
    for path in paths:
        path = pathlib.Path(path).resolve()
        digest.update(str(path).encode())
        digest.update(path.read_bytes())
    return digest.hexdigest()[:16]


# ---------------------------------------------------------------------------
# Core and plugin
# ---------------------------------------------------------------------------

def sdl_library(binary):
    """The SDL2 dylib the binary loads. A binary with SDL2 inside cannot be guarded, so it is refused."""
    for line in run_tool(["/usr/bin/otool", "-L", binary]).splitlines()[1:]:
        path = line.strip().split(" (")[0]
        if re.search(r"libSDL2[^/]*\.dylib$", path):
            if not os.path.isabs(path) or not os.path.exists(path):
                raise SetupError("SDL2 of %s is %s, which does not exist here" % (binary, path))
            return path
    raise SetupError("%s does not load SDL2 as a dylib. The core cannot hide and mute it, so it will not be started." % binary)


def sdl_headers(library):
    for base in (pathlib.Path(library).parent.parent, pathlib.Path(library).resolve().parent.parent):
        if (base / "include" / "SDL2" / "SDL.h").exists():
            return base / "include" / "SDL2"
    raise SetupError("no SDL2 headers next to %s" % library)


def build_core(library):
    """Compiles the core and the guard test for one SDL2 dylib, once per change of either."""
    sources = [CORE / "shim.m", CORE / "guard_test.c", CORE / "playtest_plugin.h"]
    out = cache() / ("core-" + file_key(*sources, library))
    core = out / "playtest_core.dylib"
    if core.exists():
        return core
    building = out.with_name(out.name + ".%d" % os.getpid())
    building.mkdir(parents=True, exist_ok=True)
    include = ["-I", CORE, "-I", sdl_headers(library)]
    frameworks = [part for name in ("AppKit", "OpenGL", "AudioToolbox", "CoreAudio", "ApplicationServices") for part in ("-framework", name)]
    run_tool(["/usr/bin/clang", "-dynamiclib", "-fobjc-arc", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-o", building / core.name, *include,
              CORE / "shim.m", library, "-lc++", *frameworks])
    run_tool(["/usr/bin/clang", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-o", building / "guard_test", *include, CORE / "guard_test.c", library,
              "-framework", "OpenGL"])
    try:
        building.rename(out)
    except OSError:
        shutil.rmtree(building, ignore_errors=True)  # another run was faster
    return core


def cache():
    path = pathlib.Path(os.environ.get("PLAYTEST_CACHE") or home() / "cache" / "playtest")
    path.mkdir(parents=True, exist_ok=True)
    return path


# SDL functions of these families act on windows, input or sound. The core must replace every one the game
# imports, except the ones that only answer questions or work on data the core does not own.
_GUARDED = re.compile(r"^_SDL_(\w*(GameController|Joystick|Haptic|Mouse|Cursor|Keyboard|ModState|Clipboard|Grab|Fullscreen|MessageBox)\w*"
                      r"|(Show|Raise|Hide|Maximize|Minimize|Restore|Flash)Window|CreateWindow\w*|SetWindow(Input|Always|Modal)\w*"
                      r"|\w*(PollEvent|WaitEvent|PeepEvents)\w*|(Open|Close|Pause|Lock|Unlock|Queue|Dequeue)Audio\w*|\w*Queued?Audio\w*"
                      r"|GL_SwapWindow|OpenURL|Init|InitSubSystem|GetTicks\w*|GetPerformance\w*|Delay)$")
_HARMLESS = {"_SDL_CreateSystemCursor", "_SDL_CreateCursor", "_SDL_CreateColorCursor", "_SDL_FreeCursor", "_SDL_GetCursor", "_SDL_GetDefaultCursor",
             "_SDL_GameControllerAddMapping", "_SDL_GameControllerAddMappingsFromRW", "_SDL_JoystickGetGUIDString", "_SDL_JoystickGetGUIDFromString",
             "_SDL_GameControllerGetButtonFromString", "_SDL_GameControllerGetAxisFromString", "_SDL_GameControllerGetStringForButton",
             "_SDL_GameControllerGetStringForAxis", "_SDL_LockJoysticks", "_SDL_UnlockJoysticks", "_SDL_IsTextInputActive", "_SDL_HideWindow",
             # libusb controllers only (not in local builds); without a joystick subsystem SDL refuses them
             "_SDL_JoystickAttachVirtual", "_SDL_JoystickAttachVirtualEx", "_SDL_JoystickSetVirtualAxis", "_SDL_JoystickSetVirtualButton",
             "_SDL_JoystickDetachVirtual"}


def uncovered_functions(binary, core):
    imports = set(re.findall(r"_SDL_\w+", run_tool(["/usr/bin/nm", "-u", binary])))
    replaced = {"_" + name for name in re.findall(r"_interpose_(SDL_\w+)", run_tool(["/usr/bin/nm", core]))}
    return sorted(name for name in imports - replaced - _HARMLESS if _GUARDED.match(name))


def build_plugin(worktree, game, build_dir):
    env = dict(os.environ, PLAYTEST_CACHE=str(cache()))
    result = subprocess.run([str(ROOT / "build_plugin.sh"), str(worktree), game, "--build-dir", str(build_dir)], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, env=env)
    if result.returncode != 0:
        raise SetupError("the %s plugin does not build against %s:\n%s" % (game, build_dir, result.stderr[-3000:]))
    return pathlib.Path(result.stdout.strip().splitlines()[-1])


def template_map(worktree, build_dir, template, data_dir, target):
    """Writes the map.json of a map editor template, made by the editor's own code of that worktree."""
    editor, core = worktree / "tools" / "mapmaker" / "src", worktree / "libs"
    sources = [CORE / "map_template.cpp"] + [editor / name for name in ("templates.cpp", "course_import.cpp", "document.cpp")]
    libraries = sorted(build_dir.rglob("libnectar_mapcore.a")) + sorted(build_dir.rglob("libnectar_assets.a"))
    if len(libraries) != 2:
        raise SetupError("%s has no built map libraries" % build_dir)
    headers = sorted(editor.glob("*.h")) + sorted(editor.glob("*.inc"))
    tool = cache() / ("map-template-" + file_key(*sources, *headers, *libraries))
    if not tool.exists():
        include = [part for folder in (editor, core / "nectar_mapcore" / "include", core / "nectar_assets" / "include") for part in ("-I", folder)]
        building = tool.with_name("%s.%d" % (tool.name, os.getpid()))
        run_tool(["/usr/bin/clang++", "-std=c++17", "-O1", "-w", "-o", building, *include, *sources, *libraries])
        building.rename(tool)
    run_tool([tool, template, data_dir, target])


# ---------------------------------------------------------------------------
# Watching from outside
# ---------------------------------------------------------------------------

class Screen:
    """Asks the window server which processes have windows on screen. Independent of the core; needs no
    screen-recording permission, because it reads owners and sizes, not names or contents."""

    def __init__(self):
        cg = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        cg.CGWindowListCopyWindowInfo.restype = ctypes.c_void_p
        cg.CGWindowListCopyWindowInfo.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
        cf.CFArrayGetCount.restype = ctypes.c_long
        cf.CFArrayGetCount.argtypes = [ctypes.c_void_p]
        cf.CFArrayGetValueAtIndex.restype = ctypes.c_void_p
        cf.CFArrayGetValueAtIndex.argtypes = [ctypes.c_void_p, ctypes.c_long]
        cf.CFDictionaryGetValue.restype = ctypes.c_void_p
        cf.CFDictionaryGetValue.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        cf.CFNumberGetValue.argtypes = [ctypes.c_void_p, ctypes.c_long, ctypes.c_void_p]
        cf.CFRelease.argtypes = [ctypes.c_void_p]
        self.cg, self.cf = cg, cf
        self.owner = ctypes.c_void_p.in_dll(cg, "kCGWindowOwnerPID")
        self.layer = ctypes.c_void_p.in_dll(cg, "kCGWindowLayer")

    def _number(self, info, key):
        value = ctypes.c_int64(0)
        ref = self.cf.CFDictionaryGetValue(info, key)
        if ref:
            self.cf.CFNumberGetValue(ref, 4, ctypes.byref(value))  # kCFNumberSInt64Type
        return value.value

    def windows(self):
        """[(owner pid, layer)] of the windows on screen, front to back."""
        array = self.cg.CGWindowListCopyWindowInfo(1, 0)  # kCGWindowListOptionOnScreenOnly
        if not array:
            return []
        try:
            infos = [self.cf.CFArrayGetValueAtIndex(array, i) for i in range(self.cf.CFArrayGetCount(array))]
            return [(self._number(info, self.owner), self._number(info, self.layer)) for info in infos]
        finally:
            self.cf.CFRelease(array)

    def shows(self, pid):
        return any(owner == pid for owner, _ in self.windows())


REAL_DATA = ("~/Library/Application Support/Open Nectar", "~/.local/share/pikmin-native", "~/.local/share/pikmin-native-debug",
             "~/OpenNectar-launcher-fixes", "~/OpenNectar-old-saves.noindex", "~/OpenNectar-p2mac")


def real_data_snapshot():
    """Size and time of every file in the real data folders. Compared after the run."""
    found = {}
    for root in REAL_DATA:
        for folder, _, files in os.walk(os.path.expanduser(root)):
            for name in files:
                path = os.path.join(folder, name)
                try:
                    info = os.lstat(path)
                except OSError:
                    continue
                found[path] = (info.st_size, info.st_mtime_ns)
    return found


class Permit:
    """At most `count` games at once, over all agents. The kernel frees the lock even when a run is killed."""

    def __init__(self, count=2, wait=1800):
        folder = home() / "locks"
        folder.mkdir(parents=True, exist_ok=True)
        start, said = time.monotonic(), False
        while True:
            for i in range(count):
                self.file = open(folder / ("game.%d" % i), "a+")
                try:
                    fcntl.flock(self.file, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    self.file.seek(0)
                    self.file.truncate()
                    self.file.write("pid=%d since %s\n" % (os.getpid(), time.strftime("%H:%M:%S")))
                    self.file.flush()
                    self.waited = time.monotonic() - start
                    return
                except OSError as error:
                    self.file.close()
                    if error.errno not in (errno.EAGAIN, errno.EACCES):
                        raise
            if time.monotonic() - start > wait:
                raise SetupError("no permit for a game after %d s (%d games are running)" % (wait, count))
            if not said:
                print("waiting for a permit, %d games are running" % count, flush=True)
                said = True
            time.sleep(1)

    def release(self):
        self.file.close()


# ---------------------------------------------------------------------------
# Process
# ---------------------------------------------------------------------------

class GameProcess:
    """One game under the core. next_frames() is the only way time passes in it."""

    def __init__(self, binary, core, cwd, run_dir, plugin=None, env=None, wall_limit=300.0, hang_limit=4.0, on_log=None, boot_hang_limit=20.0, args=()):
        self.binary, self.run_dir = pathlib.Path(binary), pathlib.Path(run_dir)
        self.on_log, self.log_lines, self.log_trip = on_log, [], None
        self.frame, self.start_info, self.replies, self.shots = None, None, {}, {}
        self.buffer, self.inbox = b"", []
        self.hang = HangJudge(hang_limit)
        self.boot_hang_limit = boot_hang_limit
        self.max_gap = {"cpu": 0.0, "blocked": 0.0}
        self.cpu_seconds, self.sample_seconds = 0.0, 0.0
        self.screen, self.screen_checked, self.window_checks = Screen(), 0.0, 0
        self.exit_code = None
        ours, theirs = socket.socketpair()
        self.socket = ours
        full = {"PATH": "/usr/bin:/bin", "LANG": "en_US.UTF-8", "HOME": str(run_dir / "home"), "TMPDIR": str(run_dir / "tmp"),
                "XDG_DATA_HOME": str(run_dir / "xdg"), "XDG_CONFIG_HOME": str(run_dir / "xdg"), "SDL_AUDIODRIVER": "dummy",
                "OPEN_NECTAR_NO_DISCORD": "1", "DYLD_INSERT_LIBRARIES": str(core), "PLAYTEST_FD": str(theirs.fileno()),
                "PLAYTEST_RUN_DIR": str(run_dir), "PLAYTEST_WALL_LIMIT": str(wall_limit), "PLAYTEST_PLUGIN": str(plugin or "")}
        for name, value in (env or {}).items():
            if value is None:
                full.pop(name, None)
            else:
                full[name] = str(value)
        for folder in ("home", "tmp", "xdg"):
            (self.run_dir / folder).mkdir(exist_ok=True)
        self.log_path = self.run_dir / "game.log"
        self.started = time.monotonic()
        self.process = subprocess.Popen([str(binary), *map(str, args)], cwd=str(cwd), env=full, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, pass_fds=[theirs.fileno()])
        theirs.close()
        self.reader = threading.Thread(target=self._read_log, daemon=True)
        self.reader.start()
        self.hang.reset(time.monotonic())

    def _read_log(self):
        with open(self.log_path, "w", buffering=1, errors="replace") as log:
            for raw in iter(self.process.stdout.readline, b""):
                text = raw.decode("utf-8", "replace").rstrip("\n")
                log.write(text + "\n")
                self.log_lines.append(text)
                if self.on_log and not self.log_trip:
                    self.log_trip = self.on_log(text)

    def send(self, line):
        try:
            self.socket.sendall(line.encode() + b"\n")
        except OSError:
            self._ended()

    def _receive(self, timeout):
        """Moves waiting lines of the core into the inbox."""
        ready, _, _ = select.select([self.socket], [], [], timeout)
        if not ready:
            return
        try:
            data = self.socket.recv(1 << 18)
        except OSError:
            data = b""
        if not data:
            self._ended()
        lines = (self.buffer + data).split(b"\n")
        self.buffer = lines.pop()
        self.inbox += [json.loads(line.decode("utf-8", "replace")) for line in lines if line]

    def _ended(self):
        """The process is gone or closed its channel. Never returns."""
        try:
            self.exit_code = self.process.wait(timeout=15)
        except subprocess.TimeoutExpired:
            self.stop()
        self.reader.join(timeout=5)
        code = self.exit_code
        for message in self.inbox:
            if "trip" in message:
                self._core_trip(message)
        if code == 94:
            raise SetupError("the core could not start:\n" + "\n".join(self.log_lines[-10:]))
        if code in (95, 96, 97):
            raise Trip(EXIT_REASONS[code], "the core stopped the game")
        raise Crash("the game ended by itself (%s)" % describe_exit(code))

    @staticmethod
    def _core_trip(message):
        if message["trip"] == "setup":
            raise SetupError(message["detail"])
        raise Trip(message["trip"], message["detail"])

    def _dispatch(self, message):
        """Handles one line. Returns the frame when the line is one."""
        if "f" in message:
            return message
        if "beat" in message:
            limit = self.boot_hang_limit if self.frame is None or (self.frame.get("st") or {}).get("loading") else None
            reason = self.hang.beat(message, limit)
            self.cpu_seconds = message.get("cpu", 0.0)
            if self.hang.first_cpu is not None:
                self.max_gap["cpu"] = max(self.max_gap["cpu"], self.hang.last_cpu - self.hang.first_cpu)
                self.max_gap["blocked"] = max(self.max_gap["blocked"], self.hang.blocked / 10)
            if reason:
                self.sample()
                raise Trip("F10", reason)
        elif "trip" in message:
            self._core_trip(message)
        elif "reply" in message:
            self.replies[message["reply"]] = message
        elif "shot" in message:
            self.shots[message["shot"]] = message
        elif "start" in message:
            self.start_info = message
        return None

    def next_frame(self):
        return self.next_frames(1)[0]

    def next_frames(self, count):
        """Lets the game present `count` frames and returns their messages. The game then stands still until the
        next call, so input always starts at an exact frame. On a busy Mac every wait for the other process
        costs milliseconds, so a few frames at a time are much faster than one."""
        frames = []
        if self.frame is not None:
            self.send("go %d" % count)
        else:
            count = 1  # the first frame needs no permission
        self.hang.reset(time.monotonic())
        while True:
            while self.inbox:
                frame = self._dispatch(self.inbox.pop(0))
                if not frame:
                    continue
                self.frame = frame
                frames.append(frame)
                self.hang.reset(time.monotonic())
                if len(frames) == count:
                    self._outside_checks()
                    return frames
            if self.log_trip:
                raise Trip("F11", self.log_trip)
            reason = self.hang.wall(time.monotonic())
            if reason:
                self.sample()
                raise Trip("F10", reason)
            self._outside_checks()
            self._receive(0.2)

    def _outside_checks(self):
        now = time.monotonic()
        if self.log_trip:
            raise Trip("F11", self.log_trip)
        if now - self.screen_checked < 1.0:
            return
        self.screen_checked = now
        self.window_checks += 1
        if self.screen.shows(self.process.pid):
            raise Trip("F2", "the window server shows a window of the game")

    def wait_for(self, table, key, timeout=20.0):
        """A reply or a capture that belongs to the frame the game stands at, or to the next one."""
        end = time.monotonic() + timeout
        while key not in table:
            if time.monotonic() > end:
                raise Trip("F10", "the core did not answer within %.0f s" % timeout)
            for message in [self.inbox.pop(0) for _ in range(len(self.inbox))]:
                self._dispatch(message)
            if key not in table:
                self._receive(0.2)
        return table.pop(key)

    def sample(self):
        """What the process is doing, for a hang."""
        path, began = self.run_dir / "hang.sample.txt", time.monotonic()
        try:
            subprocess.run(["/usr/bin/sample", str(self.process.pid), "1", "-mayDie", "-file", str(path)], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=30)
        except (OSError, subprocess.TimeoutExpired):
            pass
        self.sample_seconds = time.monotonic() - began  # after the trip: the first one for a new binary takes long
        return path if path.exists() else None

    def quit(self, timeout=5.0):
        """Asks the game to close itself, then stops it."""
        try:
            self.send("quit")
            self.send("go 600")
            self.process.wait(timeout=timeout)
        except (Crash, Trip, SetupError, subprocess.TimeoutExpired):
            pass
        self.stop()

    def stop(self):
        """Ends the process this object started, and only that one."""
        if self.process.poll() is None:
            self.process.kill()
        self.exit_code = self.process.wait()
        self.reader.join(timeout=5)
        try:
            self.socket.close()
        except OSError:
            pass


def describe_exit(code):
    if code is None:
        return "still running"
    if code < 0:
        try:
            return "signal %s" % signal.Signals(-code).name
        except ValueError:
            return "signal %d" % -code
    return "exit code %d%s" % (code, ", " + EXIT_REASONS[code] if code in EXIT_REASONS else "")


def symbolize(crash_file, binary):
    """The crash report of the core with function names."""
    try:
        text = pathlib.Path(crash_file).read_text(errors="replace")
    except OSError:
        return []
    base = re.search(r"game text = (0x[0-9a-f]+)", text)
    pc = re.search(r"^pc (0x[0-9a-f]+)", text, re.M)
    addresses = re.findall(r"^frame \d+ (0x[0-9a-f]+)", text, re.M)
    if pc:
        addresses = [pc.group(1)] + addresses
    head = [line for line in text.splitlines() if "CRASH" in line]
    if not base or not addresses:
        return head
    try:
        names = run_tool(["/usr/bin/atos", "-o", binary, "-l", base.group(1), *addresses], timeout=60).splitlines()
    except (SetupError, subprocess.TimeoutExpired):
        names = addresses
    return head + ["pc  " + names[0]] + ["#%-2d %s" % (i, name) for i, name in enumerate(names[1:])]
