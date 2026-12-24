"""The failsafes. Pure logic on frame messages, so tests/test_watchdog.py can run it without a game.

Time here is the play clock, not the wall clock: it only moves with presented frames, and one frame counts
for at most 1/20 s. A slow or busy Mac slows the play clock down together with the game, so a limit cannot
trip because the machine is slow, and a stuck script still trips after the same few seconds of game time.
Only a game that presents no frame at all (F10) and the wall limit (F9) are judged by other clocks.
"""
import json
import math
import re

#        id: (default, highest value a scenario may ask for)
LIMITS = {
    "F3": (4.0, 12.0),         # s of a black or one-colour picture
    "F3_boot": (12.0, 30.0),   # the same before the first picture, and while the game reports a load
    "F4": (5.0, 20.0),         # s without any change of picture and state while the captain can play
    "F5": (1.5, 6.0),          # s of walking without moving
    "F6": (3, 8),              # repeats of the same (scene, ui, movie) cycle
    "F7": (3, 10),             # the same input without any effect
    "F8": (30.0, 30.0),        # s a step may take at most
    "F9": (120.0, 300.0),      # s of the whole run
    "F9_wall": (300.0, 300.0), # wall-clock seconds of the whole run
    "F10": (4.0, 20.0),        # s without a frame, see HangJudge
    "F11": (200, 2000),        # repeats of one log line
    "F12": (10.0, 30.0),       # s of gameplay without progress
}
MAX_FRAME_TIME = 0.05
FLAT_SHARE = 0.004      # share of picture samples that may differ from the common colour in a "flat" picture
STILL_SHARE = 0.0005    # share of samples that may change in a "still" picture
WALL_DISTANCE = 15.0    # units
PLAY_SCENES = ("gameplay", "cave", "battle", "challenge")


class Trip(Exception):
    """A failsafe ended the run."""

    def __init__(self, failsafe, reason):
        super().__init__("%s: %s" % (failsafe, reason))
        self.failsafe, self.reason = failsafe, reason


def resolve_limits(overrides):
    limits = {name: default for name, (default, _) in LIMITS.items()}
    for name, value in (overrides or {}).items():
        if name not in LIMITS:
            raise ValueError("unknown limit %s (known: %s)" % (name, ", ".join(LIMITS)))
        limits[name] = max(0.1, min(float(value), LIMITS[name][1]))
    return limits


def position(state, who="captain"):
    captain = (state or {}).get(who) or {}
    x, z = captain.get("x"), captain.get("z")
    return None if x is None or z is None else (float(x), float(z))


def signature(state):
    """Everything that can change because of an input, without clocks and positions."""
    state = state or {}
    keys = ("scene", "scene_raw", "ui", "ui_sel", "ui_text", "movie", "paused", "control", "day", "stage", "course", "floor", "pikmin", "squad2")
    captain = state.get("captain") or {}
    second = state.get("captain2") or {}
    return json.dumps([state.get(key) for key in keys] + [captain.get("state"), captain.get("hp"), second.get("state"), second.get("hp")], sort_keys=True)


def playing(state):
    """The captain is on the field and the script could play."""
    state = state or {}
    return (state.get("scene") in PLAY_SCENES and not state.get("paused") and state.get("ui") is None
            and state.get("movie") is None and not state.get("loading"))


class PlayClock:
    def __init__(self):
        self.time, self.last = 0.0, None

    def advance(self, clock):
        step = 0.0 if self.last is None else min(MAX_FRAME_TIME, max(0.0, clock - self.last))
        self.last = clock
        self.time += step
        return step


class HangJudge:
    """F10. Counts beats of a thread inside the game process (ten a second), not seconds: on a starved
    machine that thread starves too. Without a frame the game is

    - spinning, when the game thread burned `limit` seconds of CPU time, or
    - blocked, when `limit` seconds of beats passed and the thread waited in all of them, or
    - lost, after 60 wall seconds whatever the reason.
    """

    def __init__(self, limit, wall_limit=60.0):
        self.limit, self.wall_limit = limit, wall_limit
        self.reset(0.0)

    def reset(self, wall):
        self.start, self.first_cpu, self.last_cpu, self.blocked, self.waiting = wall, None, None, 0, 0

    def beat(self, message, limit=None):
        """Returns a reason when the game hangs."""
        limit = limit or self.limit
        cpu = message.get("cpu", 0.0)
        if message.get("waiting"):
            # Normal for a moment: a beat that was sent before the game saw our last line.
            self.first_cpu, self.last_cpu, self.blocked = cpu, cpu, 0
            self.waiting += 1
            return "core and runner wait for each other" if self.waiting > 100 else None
        if self.first_cpu is None:
            self.first_cpu, self.last_cpu = cpu, cpu
        # 3 is TH_STATE_WAITING. A runnable thread that gets no CPU is a slow machine, not a hang.
        idle = message.get("state") == 3 and cpu - self.last_cpu < 0.002
        self.blocked = self.blocked + 1 if idle else 0
        self.last_cpu = cpu
        if cpu - self.first_cpu >= limit:
            return "the game thread used %.1f s of CPU time without presenting a frame" % (cpu - self.first_cpu)
        if self.blocked >= limit * 10:
            return "the game thread has been blocked for %.1f s without presenting a frame" % (self.blocked / 10)
        return None

    def wall(self, now):
        if now - self.start > self.wall_limit:
            return "no frame for %.0f s of wall-clock time" % (now - self.start)
        return None


class LogJudge:
    """F11. One line that repeats, or a line that says the game is broken."""

    def __init__(self, limit, fatal=(), ignore=()):
        self.limit = int(limit)
        self.fatal = [re.compile(pattern) for pattern in fatal]
        self.ignore = [re.compile(pattern) for pattern in ignore]
        self.counts = {}

    def line(self, text):
        """Returns a reason when the line stops the run."""
        if text.startswith("[playtest]") and "the same line" not in text:
            return None
        if any(pattern.search(text) for pattern in self.ignore):
            return None
        for pattern in self.fatal:
            if pattern.search(text):
                return "the log says: %s" % text[:200]
        key = re.sub(r"0x[0-9a-fA-F]+|\d+", "#", text)
        if not key.strip():
            return None
        self.counts[key] = self.counts.get(key, 0) + 1
        if self.counts[key] >= self.limit:
            return "the same log line came %d times: %s" % (self.counts[key], text[:160])
        return None

    def quiet(self):
        """Called every few seconds of play: old lines count less, so a slow periodic line never adds up."""
        self.counts = {key: count // 2 for key, count in self.counts.items() if count > 1}


class Watchdog:
    def __init__(self, limits=None):
        self.limits = resolve_limits(limits)
        self.clock = PlayClock()
        self.who = "captain"  # the one the script moves; "captain2" while a step uses the second pad
        self.base_limits = dict(self.limits)
        self.had_picture = False
        self.flat = self.still = self.idle = self.tick_still = self.unreadable = 0.0
        self.last_picture = -1
        self.last_tick = None
        self.still_key = self.idle_key = None
        self.cycle = []
        self.push = 0.0
        self.push_anchor = None
        self.sidesteps = 0
        self.press_name, self.press_count, self.press_due, self.press_signature = None, 0, 0.0, None
        self.press_position = None
        self.ambient, self.recent_diffs = 0.0, []

    @property
    def time(self):
        return self.clock.time

    def step_started(self, overrides):
        self.limits = dict(self.base_limits)
        if overrides:
            wanted = resolve_limits(overrides)
            for name in overrides:
                self.limits[name] = wanted[name]
        self.sidesteps = 0
        self.push, self.push_anchor = 0.0, None

    def step_finished(self):
        self.idle = 0.0

    def press(self, name, wait, state):
        """An input is about to be sent. `wait` is how long it may take to show an effect."""
        if name != self.press_name or self.press_count == 0:
            self.press_name, self.press_count = name, 0
            self.press_signature, self.press_position = signature(state), position(state, self.who)
        self.press_count += 1
        self.press_due = self.time + wait

    @property
    def input_had_effect(self):
        """Did anything change since the last press? The press step paces itself with it."""
        return self.press_count == 0

    def frame(self, frame, stick=0.0):
        """Judges one frame. `stick` is how far the script pushes the walking stick (0 to 1). Returns
        "sidestep" once per step when the captain does not get ahead, raises Trip for everything else."""
        state = frame.get("st") or {}
        picture = frame.get("pic") or {}
        dt = self.clock.advance(frame.get("clock", 0.0))
        limits = self.limits

        self._blank(picture, state, dt, limits)
        fresh = picture.get("n", 0) != self.last_picture
        self.last_picture = picture.get("n", 0)

        key = (signature(state), position(state), position(state, "captain2"))
        if self.press_count:
            if fresh:
                self._input_effect(picture)
            here, before = position(state, self.who), self.press_position
            if key[0] != self.press_signature or (here and before and math.hypot(here[0] - before[0], here[1] - before[1]) > 5):
                self._effect_seen()
            if self.press_count >= limits["F7"] and self.time >= self.press_due:
                raise Trip("F7", "%s was sent %d times and nothing changed" % (self.press_name, self.press_count))
        elif fresh:
            self.recent_diffs = (self.recent_diffs + [picture.get("diff", 0.0)])[-10:]

        self._cycle(state, limits)

        if playing(state):
            if key != self.still_key or picture.get("diff", 1.0) > STILL_SHARE:
                self.still = 0.0
            else:
                self.still += dt
            tick = state.get("tick")
            self.tick_still = self.tick_still + dt if tick is not None and tick == self.last_tick else 0.0
            self.last_tick = tick
            if self.still >= limits["F4"]:
                raise Trip("F4", "picture and state have not changed for %.1f s" % self.still)
            if self.tick_still >= limits["F4"]:
                raise Trip("F4", "the game's simulation has stood still for %.1f s" % self.tick_still)
        else:
            self.still = self.tick_still = 0.0
        self.still_key = key

        self._progress(state, dt, limits)
        if self.time > limits["F9"]:
            raise Trip("F9", "the run took more than %.0f s of play" % limits["F9"])
        return self._wall(state, stick, dt, limits)

    def _blank(self, picture, state, dt, limits):
        if not picture.get("ok"):
            self.unreadable += dt
            if self.unreadable > limits["F3"]:
                raise Trip("F3", "the picture cannot be read")
            return
        self.unreadable = 0.0
        if picture.get("busy", 1.0) >= FLAT_SHARE:
            self.had_picture, self.flat = True, 0.0
            return
        self.flat += dt
        limit = limits["F3"] if self.had_picture and not state.get("loading") else max(limits["F3"], limits["F3_boot"])
        if self.flat >= limit:
            colour = "black" if picture.get("luma", 0) < 8 else "one flat colour (brightness %.0f of 255)" % picture["luma"]
            raise Trip("F3", "the picture has been %s for %.1f s" % (colour, self.flat))

    def _input_effect(self, picture):
        """In a still menu a changed picture is an effect too. In a moving scene it proves nothing."""
        ambient = max(self.recent_diffs[-10:] or [1.0])
        if picture.get("diff", 0.0) > ambient * 1.5 + 0.001:
            self._effect_seen()

    def _effect_seen(self):
        self.press_count = 0

    def _cycle(self, state, limits):
        node = (state.get("scene"), state.get("ui"), state.get("movie"))
        if self.cycle and self.cycle[-1] == node:
            return
        self.cycle = (self.cycle + [node])[-64:]
        repeats = int(limits["F6"])
        for length in range(2, 9):
            if len(self.cycle) < length * repeats:
                break
            tail = self.cycle[-length * repeats:]
            if all(tail[i] == tail[i % length] for i in range(len(tail))):
                names = " > ".join("/".join(str(part) for part in item if part is not None) or "none" for item in tail[:length])
                raise Trip("F6", "the game went %d times through the same cycle: %s" % (repeats, names))

    def _progress(self, state, dt, limits):
        if state.get("scene") not in PLAY_SCENES or state.get("movie") is not None or state.get("loading"):
            self.idle, self.idle_key = 0.0, None
            return
        place = lambda where: where and (round(where[0] / 10), round(where[1] / 10))
        key = (place(position(state)), place(position(state, "captain2")), json.dumps((state.get("pikmin") or {}).get("squad")), state.get("ui"),
               state.get("movie"))
        if key != self.idle_key:
            self.idle_key, self.idle = key, 0.0
            return
        self.idle += dt
        if self.idle >= limits["F12"]:
            raise Trip("F12", "%.0f s of gameplay without progress: no step finished, captain, squad and ui are the same" % self.idle)

    def _wall(self, state, stick, dt, limits):
        where = position(state, self.who)
        if stick < 0.5 or where is None or not playing(state) or state.get("control") is False:
            self.push, self.push_anchor = 0.0, where
            return None
        if self.push_anchor is None or math.hypot(where[0] - self.push_anchor[0], where[1] - self.push_anchor[1]) >= WALL_DISTANCE:
            self.push, self.push_anchor = 0.0, where
            return None
        self.push += dt
        if self.push < limits["F5"]:
            return None
        self.push, self.push_anchor = 0.0, where
        self.sidesteps += 1
        if self.sidesteps == 1:
            return "sidestep"
        raise Trip("F5", "the stick is held and the captain stays at %.0f, %.0f (a sidestep did not help)" % where)
