"""One play-test: the input state, the scenario steps and the evidence.

A step is a goal with a deadline. Every method of Session that is listed in STEPS is one step type, both for JSON
scenarios ({"press": "A", "until": "..."}) and for Python ones (game.press("A", until="...")).
"""
import collections
import json
import math
import re
import time

from . import pictures
from .conditions import Condition, ConditionError
from .game import SetupError
from .watchdog import Trip, Watchdog, position, signature

# SDL controller buttons. A game's config maps its own names on top; "lt" and "rt" are the analog triggers.
BUTTONS = {"A": 0, "B": 1, "X": 2, "Y": 3, "BACK": 4, "START": 6, "L3": 7, "R3": 8, "L": 9, "R1": 10, "UP": 11, "DOWN": 12, "LEFT": 13, "RIGHT": 14}
KEYS = {"Return": 40, "Escape": 41, "Backspace": 42, "Tab": 43, "Space": 44, "Minus": 45, "Equals": 46, "Slash": 56, "Right": 79, "Left": 80, "Down": 81,
        "Up": 82, "LCtrl": 224, "LShift": 225, "LAlt": 226, "RCtrl": 228, "RShift": 229, "RAlt": 230}
KEYS.update({chr(ord("A") + i): 4 + i for i in range(26)})
KEYS.update({str((i + 1) % 10): 30 + i for i in range(10)})
KEYS.update({"F%d" % (i + 1): 58 + i for i in range(12)})
MOUSE = {"left": 1, "middle": 2, "right": 4}

FUNCTIONS = ("near", "changed", "log")
COMMON = {"deadline", "limits", "when", "note", "pad"}


class ExpectationFailed(Exception):
    """The game did something else than the scenario expects. A result, not a tool error."""


class Session:
    # Step name: (allowed options, default deadline in seconds of play).
    STEPS = {
        "press": ({"until", "times", "hold", "wait"}, 15), "hold": ({"seconds", "until"}, 15), "walk_to": ({"tolerance", "speed"}, 20),
        "command": ({"reply"}, 15), "wait_until": (set(), 20), "expect": ({"within"}, 15), "capture": (set(), 5), "log_expect": ({"within"}, 15),
        "log_never": (set(), 5), "click": ({"button", "until", "times"}, 15), "point": (set(), 5), "wheel": (set(), 5), "type": (set(), 5),
        "wait": (set(), 10), "pads": (set(), 5), "speed": (set(), 5), "fault": (set(), 30),
    }

    BATCH = 3  # frames per tick. Input changes and conditions are looked at every BATCH frames (1/20 s).

    def __init__(self, game, buttons, limits=None, run_dir=None, max_captures=60, sheet_every=1.5):
        self.game, self.run_dir = game, run_dir
        self.watch = Watchdog(limits)
        self.button_map = dict(BUTTONS, **(buttons or {}))
        self.buttons, self.keys = set(), set()
        self.stick, self.cstick, self.triggers = (0.0, 0.0), (0.0, 0.0), (0.0, 0.0)
        self.mouse, self.mouse_buttons = None, 0
        self.pad = 0  # the controller that buttons and sticks of the current step belong to
        self.sent = {}
        self.state, self.frame = {}, None
        self.rows, self.inputs = collections.deque(maxlen=20), collections.deque(maxlen=60)
        self.last_row = -1.0
        self.telemetry = open(run_dir / "telemetry.jsonl", "w") if run_dir else None
        self.telemetry_rows = 0
        self.captures, self.sheet, self.max_captures = [], collections.deque(maxlen=6), max_captures
        self.sheet_every, self.sheet_due, self.ids = sheet_every, 0.0, 0
        self.step_name, self.step_index, self.step_end, self.steps_done = "start", 0, None, 0
        self.step_signature, self.step_log = None, 0
        self.step_began = (0.0, time.monotonic())  # play clock, wall clock
        self.sidestep = 0.0
        self.replies = []

    # -- frames ------------------------------------------------------------

    def _send_inputs(self):
        mask, triggers = 0, list(self.triggers)
        for name in self.buttons:
            code = self.button_map[name]
            if code in ("lt", "rt"):
                triggers[code == "rt"] = 1.0
            else:
                mask |= 1 << code
        clamp = lambda value: int(max(-1.0, min(1.0, value)) * 32767)
        lines = {"pad": "pad %d %d %d %d %d %d %d %d" % (self.pad, mask, clamp(self.stick[0]), clamp(-self.stick[1]), clamp(self.cstick[0]), clamp(-self.cstick[1]),
                                                       clamp(triggers[0]), clamp(triggers[1]))}
        if self.mouse:
            lines["mouse"] = "mouse %d %d %d" % (self.mouse[0], self.mouse[1], self.mouse_buttons)
        for kind, line in lines.items():
            if self.sent.get(kind) != line:
                self.game.send(line)
                self.sent[kind] = line
        for code in self.sent.get("keys", set()) ^ self.keys:
            self.game.send("key %d %d" % (code, code in self.keys))
        self.sent["keys"] = set(self.keys)

    def tick(self):
        """Lets the game present BATCH frames and judges each. Everything in a run happens through this."""
        self._send_inputs()
        for frame in self.game.next_frames(self.BATCH):
            self._judge(frame)
        if self.watch.time >= self.sheet_due and frame["pic"].get("ok"):
            self.sheet_due = self.watch.time + self.sheet_every
            self._grab(320, None)
        self._collect_shots()

    def _judge(self, frame):
        self.frame, state, before = frame, frame.get("st") or {}, self.watch.time
        self.state = dict(state, frame=frame["f"], clock=frame["clock"], fps=frame["fps"], pic=frame["pic"], rumble=frame.get("rumble", 0))
        event = self.watch.frame(frame, math.hypot(*self.stick))
        self.state["t"] = self.watch.time
        self._record()
        if event == "sidestep":
            self.note_input("sidestep")
            self.sidestep = 0.6
        self.sidestep = max(0.0, self.sidestep - (self.watch.time - before))
        if state.get("goto_error"):
            raise ExpectationFailed("goto: " + state["goto_error"])
        if self.step_end is not None and self.watch.time > self.step_end:
            raise Trip("F8", "the step did not finish within its deadline")

    def _record(self):
        row = {key: value for key, value in self.state.items() if key not in ("ui_text",)}
        changed = signature(self.state) != self.rows[-1][1] if self.rows else True
        if changed or self.watch.time - self.last_row >= 0.25:
            self.last_row = self.watch.time
            self.rows.append((row, signature(self.state)))
            if self.telemetry and self.telemetry_rows < 5000:
                self.telemetry_rows += 1
                self.telemetry.write(json.dumps(dict(self.state, step=self.step_index)) + "\n")

    def note_input(self, text):
        self.inputs.append({"t": round(self.watch.time, 2), "frame": self.state.get("frame"), "step": self.step_index, "input": text})

    # -- pictures ----------------------------------------------------------

    def _grab(self, width, name):
        self.ids += 1
        raw = self.run_dir / ("shot-%d.raw" % self.ids)
        self.game.send("shot %d %d %s" % (self.ids, width, raw))
        self.captures.append({"id": self.ids, "raw": raw, "name": name, "frame": None, "t": self.watch.time})

    def _collect_shots(self):
        for capture in [c for c in self.captures if c["frame"] is None and c["id"] in self.game.shots]:
            message = self.game.shots.pop(capture["id"])
            capture["frame"], capture["ok"] = message["frame"], message["ok"]
            if not message["ok"]:
                self.captures.remove(capture)
                continue
            folder = self.run_dir / "captures"
            folder.mkdir(exist_ok=True)
            capture["png"] = folder / ("%s.png" % capture["name"] if capture["name"] else "auto-%06d.png" % message["frame"])
            pictures.write_png(capture["png"], *pictures.read_raw(capture["raw"]))
            capture["raw"].unlink()
            if capture["name"]:
                continue
            if len(self.sheet) == self.sheet.maxlen:  # only the last automatic pictures are kept
                old = self.sheet[0]
                old["png"].unlink()
                self.captures.remove(old)
            self.sheet.append(capture)

    def contact_sheet(self):
        shots = sorted([c for c in self.captures if c.get("png")], key=lambda c: c["frame"])[-6:]
        path = self.run_dir / "sheet.png"
        ok = pictures.contact_sheet(path, [("f%d %.1fs" % (c["frame"], c["t"]), c["png"]) for c in shots])
        return path if ok else None

    # -- conditions --------------------------------------------------------

    def _functions(self):
        def near(x, z, radius):
            here = position(self.state, self.watch.who)
            return here is not None and math.hypot(here[0] - x, here[1] - z) <= radius

        def changed(path):
            value = lambda state: Condition(path)(state)
            return value(self.state) != value(self.step_state)

        def log(pattern):
            return any(re.search(pattern, line) for line in self.game.log_lines[self.step_log:])

        return {"near": near, "changed": changed, "log": log}

    def true(self, condition):
        if not isinstance(condition, Condition):
            condition = Condition(condition, FUNCTIONS)
        return bool(condition(self.state, self._functions()))

    # -- running steps -----------------------------------------------------

    def step(self, spec):
        """Runs one JSON step. `check_step` has already refused anything malformed."""
        name = next(key for key in spec if key in self.STEPS)
        options = {key: value for key, value in spec.items() if key != name and key not in COMMON}
        self.run_step(name, spec[name], options, {key: spec[key] for key in COMMON if key in spec})

    def __getattr__(self, name):
        """Python scenarios: game.press("A", until="...") is the step {"press": "A", "until": "..."}."""
        if name not in Session.STEPS:
            raise AttributeError("Session has no %s" % name)

        def step(value, **options):
            spec = dict(options, **{name: value})
            check_step(spec, "%s after step %d" % (name, self.step_index), self.button_map)
            self.step(spec)
        return step

    def run_step(self, name, value, options, common):
        self.step_index += 1
        self.step_name = "%s %s" % (name, value if not isinstance(value, dict) else json.dumps(value))
        if "when" in common and not self.true(common["when"]):
            return
        limits = common.get("limits")
        self.release_pad(common.get("pad", 1) - 1)
        self.watch.step_started(limits)
        deadline = min(float(common.get("deadline", self.STEPS[name][1])), self.watch.limits["F8"])
        self.step_end = self.watch.time + deadline
        self.step_began = (self.watch.time, time.monotonic())
        self.step_state, self.step_log = dict(self.state), len(self.game.log_lines)
        try:
            getattr(self, "do_" + name)(value, **options)
        finally:
            self.release()
        self.step_end = None
        self.watch.step_finished()
        self.steps_done += 1

    def release(self):
        self.buttons.clear()
        self.keys.clear()
        self.stick, self.cstick, self.triggers, self.mouse_buttons = (0.0, 0.0), (0.0, 0.0), (0.0, 0.0), 0

    def release_pad(self, pad):
        """Later steps use another controller. The old one lets go first."""
        if pad != self.pad:
            self.game.send("pad %d 0 0 0 0 0 0 0" % self.pad)
            self.pad = pad
            self.sent.pop("pad", None)
        self.watch.who = "captain2" if pad else "captain"

    def _controls(self, names):
        """"A", "B+L", "key:Return", "mouse:left" -> callables that push and release."""
        buttons, keys, mouse = set(), set(), 0
        for name in names.split("+"):
            if name.startswith("key:"):
                keys.add(KEYS[name[4:]])
            elif name.startswith("mouse:"):
                mouse |= MOUSE[name[6:]]
            else:
                buttons.add(name)
        return buttons, keys, mouse

    def _push(self, controls, down):
        buttons, keys, mouse = controls
        if down:
            self.buttons |= buttons
            self.keys |= keys
            self.mouse_buttons |= mouse
        else:
            self.buttons -= buttons
            self.keys -= keys
            self.mouse_buttons &= ~mouse

    def _seconds(self, seconds):
        end = self.watch.time + seconds
        while self.watch.time < end:
            self.tick()

    def do_press(self, names, until=None, times=None, hold=6, wait=1.0):
        """Presses until the condition holds. The next press waits for an effect of the last one, and never comes
        while the game loads or fades."""
        times = times or (5 if until else 1)
        controls = self._controls(names)
        for _ in range(times):
            while self.state.get("loading") and not (until and self.true(until)):
                self.tick()
            if until and self.true(until):
                return
            self.watch.press(names, wait, self.state)
            self.note_input("press " + names)
            self._push(controls, True)
            for _ in range(-(-hold // self.BATCH)):
                self.tick()
            self._push(controls, False)
            end = self.watch.time + wait
            while self.watch.time < end and not (until and self.true(until)):
                self.tick()
                if self.watch.input_had_effect and until is None and self.watch.time > end - wait * 0.8:
                    break
        if until is None or self.true(until):
            return
        while not self.true(until) and self.state.get("loading"):
            self.tick()
        self._seconds_until(until, wait)
        if not self.true(until):
            raise Trip("F8", "%d presses of %s did not reach: %s" % (times, names, until))

    def _seconds_until(self, condition, seconds):
        end = self.watch.time + seconds
        while self.watch.time < end and not self.true(condition):
            self.tick()

    def do_click(self, at, button="left", until=None, times=None):
        """A mouse click at a place of the window: [0.5, 0.8] is the middle, near the bottom."""
        self.do_point(at)
        self.do_press("mouse:" + button, until=until, times=times)

    def do_point(self, at):
        size = self.game.start_info or {"w": 1280, "h": 720}
        self.mouse = (int(at[0] * size["w"]), int(at[1] * size["h"]))
        self.note_input("mouse to %.2f, %.2f" % tuple(at))
        for _ in range(3):
            self.tick()

    def do_wheel(self, notches):
        self.game.send("wheel %d" % notches)
        self.note_input("wheel %d" % notches)
        self.tick()

    def do_type(self, text):
        self.game.send("text " + text)
        self.note_input("type " + text)
        self.tick()

    def do_hold(self, what, seconds=1.0, until=None):
        """{"stick": [0, 1], "buttons": "B", "cstick": [0, 1]} for a time or until a condition."""
        self.stick, self.cstick = tuple(what.get("stick", (0, 0))), tuple(what.get("cstick", (0, 0)))
        self.triggers = tuple(what.get("triggers", (0, 0)))
        if what.get("buttons"):
            self._push(self._controls(what["buttons"]), True)
        self.note_input("hold " + json.dumps(what))
        end = self.watch.time + seconds
        while self.watch.time < end and not (until and self.true(until)):
            self.tick()
        if until and not self.true(until):
            raise Trip("F8", "holding %s for %.1f s did not reach: %s" % (json.dumps(what), seconds, until))

    def do_walk_to(self, target, tolerance=20, speed=1.0):
        """Steers the stick from the captain's position and the camera until the target is reached."""
        x, z = target
        self.note_input("walk to %.0f, %.0f" % (x, z))
        while True:
            here, camera = position(self.state, self.watch.who), self.state.get("cam2" if self.pad else "cam")
            free = self.state.get("control") if not self.pad else (self.state.get("captain2") or {}).get("state") == "walk"
            if here is None or not camera or free is False:
                self.stick = (0.0, 0.0)
                self.tick()
                continue
            dx, dz = x - here[0], z - here[1]
            distance = math.hypot(dx, dz)
            if distance <= tolerance:
                return
            angle = math.atan2(dz, dx) + (math.radians(70) if self.sidestep > 0 else 0.0)
            dx, dz = math.cos(angle), math.sin(angle)
            push = speed * (1.0 if distance > 60 else 0.6)
            self.stick = (push * (dx * camera["right"][0] + dz * camera["right"][1]), push * (dx * camera["fwd"][0] + dz * camera["fwd"][1]))
            self.tick()

    def do_command(self, line, reply=None):
        """A plugin command. "Not yet" answers are asked again until the deadline."""
        while True:
            self.ids += 1
            self.game.send("cmd %d %s" % (self.ids, line))
            answer = self.game.wait_for(self.game.replies, self.ids)
            if answer["rc"] != 2:
                break
            self.tick()
        self.note_input("command %s -> %s" % (line, answer["text"].strip()[:200]))
        self.replies.append({"command": line, "rc": answer["rc"], "reply": answer["text"]})
        if answer["rc"] != 0:
            raise ExpectationFailed("command %s was refused: %s" % (line, answer["text"]))
        if reply and not re.search(reply, answer["text"]):
            raise ExpectationFailed("command %s answered %r, expected %r" % (line, answer["text"][:200], reply))
        self.tick()
        return answer["text"]

    def do_wait_until(self, condition):
        while not self.true(condition):
            self.tick()

    def do_expect(self, condition, within=0.0):
        end = self.watch.time + within
        while not self.true(condition):
            if self.watch.time >= end:
                raise ExpectationFailed("expected: %s; the game says: %s" % (condition, self.describe(condition)))
            self.tick()

    def describe(self, condition):
        """The values of the names in a condition."""
        names = sorted(set(re.findall(r"[a-z_]+(?:\.[a-z_]+)*", re.sub(r"'[^']*'|\"[^\"]*\"", "", str(condition)))) - {"and", "or", "not", "is", "in", "none"})
        values = []
        for name in names:
            try:
                values.append("%s=%s" % (name, json.dumps(Condition(name)(self.state))))
            except (ConditionError, TypeError):
                pass
        return ", ".join(values) or "nothing"

    def do_capture(self, name):
        if sum(1 for c in self.captures if c["name"]) >= self.max_captures:
            raise SetupError("more than %d captures in one run" % self.max_captures)
        self._grab(960, name)
        wanted = self.captures[-1]
        for _ in range(10):
            self.tick()
            if wanted["frame"] is not None or wanted not in self.captures:
                break
        if not wanted.get("png"):
            raise Trip("F3", "the picture for %s could not be read" % name)
        with open(wanted["png"].with_suffix(".json"), "w") as f:
            json.dump(self.state, f, indent=1)

    def do_log_expect(self, pattern, within=0.0):
        end = self.watch.time + within
        while not any(re.search(pattern, line) for line in self.game.log_lines):
            if self.watch.time >= end:
                raise ExpectationFailed("the log has no line like %r" % pattern)
            self.tick()

    def do_log_never(self, pattern):
        for line in self.game.log_lines:
            if re.search(pattern, line):
                raise ExpectationFailed("the log has the line %r" % line[:200])

    def do_wait(self, seconds):
        """A short pause. Longer waits need a condition."""
        self._seconds(min(float(seconds), 5.0))

    def do_pads(self, count):
        self.game.send("pads %d" % count)
        self.tick()

    def do_speed(self, factor):
        self.game.send("speed %g" % factor)
        self.tick()

    def do_fault(self, name):
        """Selftest only: provokes a real failure inside the game."""
        self.note_input("fault " + name)
        self.game.send("fault " + name)
        while True:
            self.tick()


def check_step(spec, where, buttons=()):
    """Refuses a malformed step before a game is started."""
    if not isinstance(spec, dict):
        raise SetupError("%s: a step is an object, not %r" % (where, spec))
    names = [key for key in spec if key in Session.STEPS]
    if len(names) != 1:
        raise SetupError("%s: a step needs exactly one of %s" % (where, ", ".join(sorted(Session.STEPS))))
    allowed = Session.STEPS[names[0]][0] | COMMON | {names[0]}
    unknown = sorted(set(spec) - allowed)
    if unknown:
        raise SetupError("%s: %s does not know %s (known: %s)" % (where, names[0], ", ".join(unknown), ", ".join(sorted(allowed - {names[0]})) or "none"))
    if spec.get("pad", 1) not in (1, 2):
        raise SetupError("%s: pad is 1 or 2" % where)
    conditions = [spec[key] for key in ("until", "when") if key in spec]
    if names[0] in ("wait_until", "expect"):
        conditions.append(spec[names[0]])
    for condition in conditions:
        try:
            Condition(condition, FUNCTIONS)
        except ConditionError as error:
            raise SetupError("%s: %s" % (where, error))
    pressed = spec["press"] if names[0] == "press" else (spec["hold"].get("buttons") or "") if names[0] == "hold" else ""
    for part in filter(None, pressed.split("+")):
        known = KEYS if part.startswith("key:") else MOUSE if part.startswith("mouse:") else dict(BUTTONS, **dict(buttons))
        if part.split(":", 1)[-1] not in known:
            raise SetupError("%s: unknown button or key %s" % (where, part))
