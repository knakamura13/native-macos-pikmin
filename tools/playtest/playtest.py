#!/usr/bin/env python3
"""Play-tests a local build of Pikmin or Pikmin 2: hidden, muted, driven by goals, stopped within seconds when a script goes wrong.

  playtest list
  playtest run <scenario> [--worktree DIR]        for example: playtest run p1/smoke --worktree s3
  playtest state <p1|p2> "<command>" [--then "<command>"] [--worktree DIR]
  playtest selftest [guards|p1|p2]                provokes the failsafes on real runs
  playtest build-plugin <worktree> <p1|p2>

Exit codes: 0 pass, 1 expectation failed, 3 failsafe, 4 crash, 5 setup error. See tools/playtest/README.md.
"""
import argparse
import ctypes
import importlib.util
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import time
import traceback

ROOT = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))  # python3 -I leaves the script's folder out

from runner import game as games  # noqa: E402
from runner import guards  # noqa: E402
from runner.conditions import ConditionError  # noqa: E402
from runner.game import Crash, GameProcess, Permit, SetupError, describe_exit, home, symbolize  # noqa: E402
from runner.session import ExpectationFailed, Session, check_step  # noqa: E402
from runner.watchdog import LIMITS, LogJudge, Trip, resolve_limits  # noqa: E402

PASS, EXPECTATION, FAILSAFE, CRASH, SETUP = 0, 1, 3, 4, 5
RESULTS = {PASS: "PASS", EXPECTATION: "EXPECTATION FAILED", FAILSAFE: "FAILSAFE", CRASH: "CRASH", SETUP: "SETUP ERROR"}
SCENARIO_KEYS = {"game", "note", "save", "settings", "env", "steps", "limits", "log_never", "pads", "pad_type", "speed", "clock", "boot", "plugin", "assets", "swap_every", "msaa", "log_ignore", "args", "map", "players"}
# These belong to the harness. A run that could set them could leave its folder or lose its guards.
RESERVED_ENV = ("DYLD_", "PLAYTEST_", "HOME", "TMPDIR", "XDG_", "NECTAR_SAVE_DIR")


# -- configuration ---------------------------------------------------------

def game_config(name):
    path = ROOT / name / "game.json"
    if not path.exists():
        raise SetupError("there is no game %s (no %s)" % (name, path))
    return json.loads(path.read_text())


def find_worktree(text):
    """A path, or the name of a worktree next to the others of PLAYTEST_WORKTREES (the sweep's slots)."""
    base = pathlib.Path(os.environ.get("PLAYTEST_WORKTREES", ROOT.parent.parent.parent))
    for path in (pathlib.Path(text or os.environ.get("PLAYTEST_WORKTREE", ROOT.parent.parent)).expanduser(), base / (text or "")):
        if (path / "games").is_dir():
            return path.resolve()
    raise SetupError("no worktree %s" % text)


def find_binary(config, build_dir):
    for name in config["binaries"]:
        if (build_dir / name).exists():
            return build_dir / name
    raise SetupError("no game binary in %s. Build it first: nbuild <worktree> %s" % (build_dir, config["build"]))


def scenarios():
    found = {}
    for path in sorted(ROOT.glob("p[0-9]/scenarios/*")):
        if path.suffix in (".json", ".py"):
            found["%s/%s" % (path.parent.parent.name, path.stem)] = path
    return found


def load_scenario(name):
    """A scenario by name (p1/smoke) or by path. JSON, or Python with a dict SCENARIO and an optional play(game)."""
    path = scenarios().get(name) or pathlib.Path(name)
    if not path.is_file():
        raise SetupError("no scenario %s. Known: %s" % (name, ", ".join(scenarios())))
    if path.suffix == ".py":
        spec = importlib.util.spec_from_file_location("scenario", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        scenario, play = dict(module.SCENARIO), getattr(module, "play", None)
    else:
        try:
            scenario, play = json.loads(path.read_text()), None
        except ValueError as error:
            raise SetupError("%s: %s" % (path, error))
    unknown = sorted(set(scenario) - SCENARIO_KEYS)
    if unknown:
        raise SetupError("%s: unknown keys %s (known: %s)" % (path, ", ".join(unknown), ", ".join(sorted(SCENARIO_KEYS))))
    scenario.setdefault("steps", [])
    return path.stem, scenario, play


# -- run folder ------------------------------------------------------------

def asset_copy(config, name):
    """One read-only APFS clone of the game's data for all runs. The person's own data is only read."""
    target = home() / "fixtures" / "assets" / name
    if target.exists():
        return target
    source = pathlib.Path(config["assets"]).expanduser()
    if not source.is_dir():
        raise SetupError("no game data in %s" % source)
    target.parent.mkdir(parents=True, exist_ok=True)
    building = target.with_name("%s.%d" % (name, os.getpid()))
    games.run_tool(["/bin/cp", "-cR", source, building])
    games.run_tool(["/bin/chmod", "-R", "a-w", building])
    building.rename(target)
    return target


def patch_assets(base, patch, target):
    """`target` becomes the game data `base` with the files of `patch` in place of the originals. A file
    NAME.hide in `patch` takes NAME away. Everything else is a link, so the shared copy is never written."""
    target.mkdir()
    changes = {path.name.lower(): path for path in patch.iterdir() if path.name != ".DS_Store"}
    for entry in (sorted(base.iterdir()) if base else []):
        change = changes.get(entry.name.lower())
        if entry.name.lower() + ".hide" in changes:
            changes.pop(entry.name.lower() + ".hide")
        elif change is None:
            (target / entry.name).symlink_to(entry)
        elif change.is_dir():
            patch_assets(entry, change, target / entry.name)
            changes.pop(entry.name.lower())
    for change in changes.values():
        if change.name.endswith(".hide"):
            raise SetupError("%s hides nothing: the game data has no such file" % change)
        if change.is_dir():
            patch_assets(None, change, target / change.name)
        else:
            shutil.copyfile(change, target / change.name)


def make_run_folder(label, config, scenario, game_name):
    root = home() / "runs"
    root.mkdir(parents=True, exist_ok=True)
    base = "%s-%s-%s" % (time.strftime("%Y%m%d-%H%M%S"), game_name, label)
    run_dir = root / base
    for i in range(2, 100):
        try:
            run_dir.mkdir()
            break
        except FileExistsError:
            run_dir = root / ("%s-%d" % (base, i))
    run_dir = run_dir.resolve()
    cwd = run_dir / "game"
    card = cwd / "save" / "card0"
    card.mkdir(parents=True)
    if scenario.get("assets"):
        patch = pathlib.Path(scenario["assets"]).expanduser()
        if not patch.is_dir():
            raise SetupError("no folder %s with changed assets" % patch)
        patch_assets(asset_copy(config, game_name), patch, cwd / "assets")
    else:
        (cwd / "assets").symlink_to(asset_copy(config, game_name))
    settings = dict(config["settings"], **scenario.get("settings", {}))
    (cwd / config["settings_file"]).write_text("".join("%s = %s\n" % item for item in settings.items()))
    if scenario.get("save"):
        source = home() / "fixtures" / "saves" / game_name / scenario["save"]
        if not source.is_dir():
            known = sorted(p.name for p in source.parent.glob("*")) if source.parent.is_dir() else []
            raise SetupError("no save fixture %s (known: %s)" % (source, ", ".join(known) or "none"))
        for name in config["save_files"]:
            shutil.copyfile(source / name, card / name)
    return run_dir, cwd


# -- one run ---------------------------------------------------------------

def raise_priority():
    """The runner answers every frame, so it must not be starved by background work of this Mac."""
    try:
        ctypes.CDLL(None).pthread_set_qos_class_self_np(0x19, 0)  # QOS_CLASS_USER_INITIATED
    except (AttributeError, OSError):
        pass


def with_options(scenario, options):
    """The scenario with --env, --set, --assets-patch and --force-msaa of the command line."""
    scenario = dict(scenario)
    for key, texts in (("env", options.env), ("settings", options.set)):
        pairs = [text.partition("=") for text in texts]
        if not all(name and equals for name, equals, _ in pairs):
            raise SetupError("--%s needs NAME=VALUE" % ("set" if key == "settings" else key))
        scenario[key] = dict(scenario.get(key, {}), **{name.strip(): value.strip() for name, _, value in pairs})
    scenario["assets"] = options.assets_patch or scenario.get("assets")
    scenario["msaa"] = options.force_msaa or scenario.get("msaa", 0)
    scenario["args"] = [str(arg) for arg in scenario.get("args", [])]
    scenario["map"] = options.map or scenario.get("map")
    if options.pads:
        scenario["pads"] = options.pads
    scenario["log_ignore"] = list(scenario.get("log_ignore", [])) + options.log_ignore
    for name in scenario["env"]:
        if name.startswith(RESERVED_ENV):
            raise SetupError("the variable %s belongs to the harness" % name)
    return scenario


def play_scenario(label, scenario, play, options):
    """Runs one scenario and returns the verdict, which is also written to the run folder."""
    scenario = with_options(scenario, options)
    name = scenario.get("game") or (options.scenario.split("/")[0] if getattr(options, "scenario", None) else None)
    config = game_config(name)
    if scenario["map"] and not config.get("map_args"):
        raise SetupError("%s has no custom maps" % config["name"])
    # A custom map starts without the title.
    boot = config["boot"] if scenario.get("boot", not scenario["map"]) is True else scenario.get("boot") or []
    steps = [(step, "boot step %d" % (i + 1)) for i, step in enumerate(boot)] + [(step, "step %d" % (i + 1)) for i, step in enumerate(scenario["steps"])]
    for step, where in steps:
        check_step(step, where, config.get("buttons", {}))
    try:
        limits = resolve_limits(scenario.get("limits"))
    except ValueError as error:
        raise SetupError(str(error))

    worktree = find_worktree(options.worktree)
    build_dir = worktree / "build" / (options.build or config["build"])
    binary = find_binary(config, build_dir)
    code_bytes = binary.read_bytes()
    unknown = sorted(name for name in scenario["settings"] if name.encode() not in code_bytes)
    if unknown:
        raise SetupError("this build has no setting %s" % ", ".join(unknown))
    core = games.build_core(games.sdl_library(binary))
    missing = games.uncovered_functions(binary, core)
    if missing:
        raise SetupError("the core does not replace these SDL functions of the game: %s. Add them to core/shim.m." % ", ".join(missing))
    guards.prove(core)
    plugin = games.build_plugin(worktree, name, build_dir) if scenario.get("plugin", True) else None
    run_dir, cwd = make_run_folder(label, config, scenario, name)
    args = scenario["args"]
    if scenario["map"]:
        # The game writes next to the map, so the run gets its own copy.
        place = cwd / "map" / "map.json"
        place.parent.mkdir()
        if pathlib.Path(scenario["map"]).is_file():
            shutil.copyfile(scenario["map"], place)
        else:
            games.template_map(worktree, build_dir, scenario["map"], asset_copy(config, name) / config["map_data"], place)
        args = args + [part.format(map=place, players=scenario.get("players", 1)) for part in config["map_args"]]

    speed = options.speed if options.speed is not None else scenario.get("speed", config.get("speed", 4))
    env = {"NECTAR_SAVE_DIR": cwd / "save", "PLAYTEST_SPEED": speed, "PLAYTEST_CLOCK": scenario.get("clock", "virtual"), "PLAYTEST_PADS": scenario.get("pads", 1),
           "PLAYTEST_PAD_TYPE": scenario.get("pad_type", 1), "PLAYTEST_SWAP_EVERY": scenario.get("swap_every", 1 if scenario["msaa"] else 10),
           "PLAYTEST_MSAA": scenario["msaa"]}
    env.update(config.get("env", {}))
    env.update(scenario.get("env", {}))
    judge = LogJudge(limits["F11"], config.get("log_fatal", []), config.get("log_ignore", []) + scenario["log_ignore"])
    before = games.real_data_snapshot()
    permit = Permit()
    process = session = None
    started = time.monotonic()
    code, failsafe, reason, trace = PASS, None, "all %d steps done" % len(steps), None

    def interrupted(number, _):
        raise KeyboardInterrupt("signal %d" % number)

    previous = {number: signal.signal(number, interrupted) for number in (signal.SIGTERM, signal.SIGHUP)}
    try:
        process = GameProcess(binary, core, cwd, run_dir, plugin, env, wall_limit=limits["F9_wall"], hang_limit=limits["F10"], on_log=judge.line, args=args)
        session = Session(process, config.get("buttons"), scenario.get("limits"), run_dir)
        session.tick()
        samples = (process.start_info or {}).get("samples")
        if scenario["msaa"] and samples != scenario["msaa"]:
            raise SetupError("asked for a window with %s samples, the driver gave %s" % (scenario["msaa"], samples))
        for step, where in steps:
            session.step(step)
        if play:
            play(session)
        for pattern in scenario.get("log_never", []):
            session.do_log_never(pattern)
    except Trip as trip:
        code, failsafe, reason = FAILSAFE, trip.failsafe, trip.reason
    except ExpectationFailed as problem:
        code, reason = EXPECTATION, str(problem)
    except Crash as crash:
        code, reason = CRASH, str(crash)
    except (SetupError, ConditionError) as error:
        code, reason = SETUP, str(error)
    except KeyboardInterrupt as stop:
        code, reason = SETUP, "stopped from outside: %s" % stop
    except Exception as error:  # a fault of the harness or of a Python scenario; the game must still end
        code, reason, trace = SETUP, "%s: %s" % (type(error).__name__, error), traceback.format_exc()
    finally:
        ended = time.monotonic()
        if process:
            process.quit() if code == PASS else process.stop()
        permit.release()
        for number, handler in previous.items():
            signal.signal(number, handler)
    wall = time.monotonic() - started

    if session:
        for _ in range(3):
            try:
                session._collect_shots()
            except (OSError, ValueError):
                break
    sheet = session.contact_sheet() if session else None
    verdict = {
        "result": RESULTS[code], "code": code, "failsafe": failsafe, "reason": reason, "scenario": label, "game": name,
        "step": session.step_index if session else 0, "step_name": session.step_name if session else None, "steps_total": len(steps),
        "step_play_seconds": round(session.watch.time - session.step_began[0], 2) if session else 0,
        "step_wall_seconds": round(ended - session.step_began[1] - process.sample_seconds, 1) if session else 0,
        "window_samples": (process.start_info or {}).get("samples") if process else None,
        "play_seconds": round(session.watch.time, 2) if session else 0, "wall_seconds": round(wall, 1), "permit_wait": round(permit.waited, 1),
        "frames": session.state.get("frame", 0) if session else 0, "exit": describe_exit(process.exit_code) if process else None,
        "pid": process.process.pid if process else None, "binary": str(binary), "worktree": str(worktree), "run_dir": str(run_dir), "speed": speed,
        "state": {k: v for k, v in session.state.items() if k != "pic"} if session else None,
        "telemetry": [row for row, _ in session.rows] if session else [], "inputs": list(session.inputs) if session else [],
        "replies": session.replies if session else [], "captures": [str(c["png"]) for c in session.captures if c.get("name") and c.get("png")] if session else [],
        "sheet": str(sheet) if sheet else None, "log": str(process.log_path) if process else None,
        "log_tail": process.log_lines[-15:] if process else [], "window_checks": process.window_checks if process else 0,
        "longest_gap": process.max_gap if process else None, "cpu_seconds": process.cpu_seconds if process else None,
        "spent_ms": dict(zip(("picture", "swap", "plugin", "wait_for_runner"), process.frame["spent"])) if process and process.frame else None, "limits": limits, "trace": trace,
    }
    if code == CRASH or (run_dir / "crash.txt").exists():
        verdict["crash"] = symbolize(run_dir / "crash.txt", binary)
    after = games.real_data_snapshot()
    verdict["real_data_changes"] = sorted(path for path in set(before) | set(after) if before.get(path) != after.get(path))[:20]
    (run_dir / "verdict.json").write_text(json.dumps(verdict, indent=1, default=str))
    return verdict


def report(verdict):
    """At most 25 lines."""
    head = verdict["result"] + (" " + verdict["failsafe"] if verdict["failsafe"] else "")
    lines = ["%s  %s/%s  (%d steps, %.1f s of play in %.1f s, %d frames)" % (head, verdict["game"], verdict["scenario"], verdict["steps_total"],
                                                                           verdict["play_seconds"], verdict["wall_seconds"], verdict["frames"])]
    if verdict["code"] != PASS:
        lines.append("at step %d of %d: %s" % (verdict["step"], verdict["steps_total"], str(verdict["step_name"])[:150]))
        lines += ["  " + line for line in verdict["reason"].splitlines()[:6]]
    for line in (verdict.get("crash") or [])[:9]:
        lines.append("  " + line[:170])
    state = verdict["state"] or {}
    if state:
        keys = ("scene", "ui", "movie", "day", "stage", "sun", "captain", "pikmin")
        lines.append("state: " + ", ".join("%s=%s" % (key, json.dumps(state.get(key))) for key in keys if state.get(key) is not None)[:400])
    if verdict["real_data_changes"]:
        lines.append("WARNING: %d files changed in the real data folders during the run (the game's sandbox cannot write there): %s"
                     % (len(verdict["real_data_changes"]), verdict["real_data_changes"][0]))
    for path in verdict["captures"][:6]:
        lines.append("capture: " + path)
    if verdict["sheet"] and verdict["code"] != PASS:
        lines.append("last pictures: " + verdict["sheet"])
    lines.append("details: %s/verdict.json" % verdict["run_dir"])
    print("\n".join(lines[:25]))


# -- commands --------------------------------------------------------------

def command_list(_):
    for name, path in scenarios().items():
        try:
            note = load_scenario(name)[1].get("note", "")
        except SetupError as error:
            note = "BROKEN: %s" % error
        print("%-28s %s" % (name, note))
    for folder in sorted((home() / "fixtures" / "saves").glob("*/*")):
        note = folder / "NOTE"
        print("save %-23s %s" % ("%s/%s" % (folder.parent.name, folder.name), note.read_text().strip() if note.exists() else ""))
    return PASS


def command_run(options):
    code = PASS
    for name in options.scenarios:
        options.scenario = name
        label, scenario, play = load_scenario(name)
        for _ in range(options.repeat):
            verdict = play_scenario(label, scenario, play, options)
            report(verdict)
            code = code or verdict["code"]
    return code


def command_state(options):
    steps = [{"command": options.command}] if options.command else []
    if not steps and not options.map:
        raise SetupError("state needs a command or --map")
    until = options.until or game_config(options.game)["state_until"]
    steps += [{"wait_until": until, "deadline": 30}]
    steps += [{"command": command} for command in options.then]
    if options.then:
        steps.append({"wait": 1})
    steps.append({"capture": "state"})
    options.scenario = None
    verdict = play_scenario("state", {"game": options.game, "save": options.save, "steps": steps}, None, options)
    report(verdict)
    if verdict["code"] == PASS:
        print(json.dumps({key: value for key, value in verdict["state"].items() if value is not None}))
    return verdict["code"]


def selftest_guards(options):
    """The proof that the core hides, mutes and isolates, again and in full."""
    core = games.build_core(games.sdl_library(find_binary(game_config("p1"), find_worktree(options.worktree) / "build" / "p1")))
    results = guards.check_guards(core, home() / "runs" / ("guards-%s" % time.strftime("%Y%m%d-%H%M%S")))
    for name, problem, detail in results:
        print("%-4s guards: %s%s" % ("FAIL" if problem else "ok", name, ", " + (problem or detail) if problem or detail else ""), flush=True)
    return not any(problem for _, problem, _ in results)


def check_case(case, verdict, process_alive):
    """What is wrong with the way a provoked run ended. Empty when the right failsafe stopped it in time."""
    problems = []
    wanted, got = case["expect"], verdict["failsafe"] or verdict["result"]
    if got != wanted:
        problems.append("ended with %s: %s" % (got, verdict["reason"]))
    clock = case.get("clock", "play")
    if verdict["step_%s_seconds" % clock] > case.get("within", 1e9):
        problems.append("took %.1f s, allowed are %.1f" % (verdict["step_%s_seconds" % clock], case["within"]))
    if case.get("reason") and case["reason"] not in verdict["reason"]:
        problems.append("another reason than expected: %s" % verdict["reason"])
    if process_alive:
        problems.append("the game still runs")
    run_dir = pathlib.Path(verdict["run_dir"])
    if case.get("sheet", True) and not (verdict["sheet"] and verdict["telemetry"] and verdict["inputs"]):
        problems.append("the verdict lacks pictures, telemetry or inputs")
    if wanted == "F10" and not (run_dir / "hang.sample.txt").exists():
        problems.append("no sample of the hanging process")
    if verdict["real_data_changes"]:
        problems.append("real data changed: %s" % verdict["real_data_changes"][0])
    return problems


def command_selftest(options):
    """Every case of <game>/selftest.json provokes one failsafe in the real game."""
    good, options.scenario = True, None
    for name in [options.what] if options.what else ["guards", "p1", "p2"]:
        if name == "guards":
            good = selftest_guards(options) and good
            continue
        path = ROOT / name / "selftest.json"
        if not path.exists():
            print("FAIL %s: no %s" % (name, path))
            good = False
            continue
        for case in json.loads(path.read_text()):
            if options.only and case["name"] not in options.only:
                continue
            verdict = play_scenario("selftest-" + case["name"], dict(case["scenario"], game=name), None, options)
            alive = verdict["pid"] and subprocess.run(["/bin/ps", "-p", str(verdict["pid"])], stdout=subprocess.DEVNULL).returncode == 0
            problems = check_case(case, verdict, alive)
            good = good and not problems
            print("%-4s %s %-10s %-5s after %4.1f s of play, %4.1f s of wall clock: %s" % (
                "FAIL" if problems else "ok", name, case["name"], case["expect"], verdict["step_play_seconds"], verdict["step_wall_seconds"],
                "; ".join(problems) + "  " + verdict["run_dir"] if problems else verdict["reason"].splitlines()[0][:130]), flush=True)
    print("selftest %s" % ("passed" if good else "FAILED"))
    return PASS if good else EXPECTATION


def command_build_plugin(options):
    return subprocess.call([str(ROOT / "build_plugin.sh"), options.worktree, options.game], env=dict(os.environ, PLAYTEST_CACHE=str(games.cache())))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("list").set_defaults(run=command_list)

    def common(sub):
        sub.add_argument("--worktree", help="worktree whose build runs, a path or a slot name")
        sub.add_argument("--build", help="folder below <worktree>/build, for example p1-asan")
        sub.add_argument("--speed", type=float, help="play at most this many times faster than real time, 0 for no limit")
        sub.add_argument("--env", action="append", default=[], metavar="NAME=VALUE", help="environment variable of the game")
        sub.add_argument("--set", action="append", default=[], metavar="KEY=VALUE", help="line of the run's pikmin_settings.conf")
        sub.add_argument("--assets-patch", metavar="DIR", help="files that replace the game data's own; NAME.hide takes NAME away")
        sub.add_argument("--log-ignore", action="append", default=[], metavar="REGEX", help="log lines that F11 accepts, to look behind a known error")
        sub.add_argument("--pads", type=int, default=0, metavar="N", help="connected controllers, default 1")
        sub.add_argument("--map", metavar="TEMPLATE|FILE", help="Pikmin 1: play a map editor template (glades, dew, ...) or a map.json")
        sub.add_argument("--force-msaa", type=int, default=0, metavar="N", help="a window with N samples per pixel")

    sub = commands.add_parser("run")
    sub.add_argument("scenarios", nargs="+")
    sub.add_argument("--repeat", type=int, default=1)
    common(sub)
    sub.set_defaults(run=command_run)
    sub = commands.add_parser("state")
    sub.add_argument("game")
    sub.add_argument("command", nargs="?")
    sub.add_argument("--then", action="append", default=[], help="another plugin command in that state")
    sub.add_argument("--until", help="condition that says the state is reached, default: state_until in the game's game.json")
    sub.add_argument("--save", help="save fixture")
    common(sub)
    sub.set_defaults(run=command_state)
    sub = commands.add_parser("selftest")
    sub.add_argument("what", nargs="?", choices=("guards", "p1", "p2"))
    sub.add_argument("--only", action="append", default=[], metavar="CASE")
    common(sub)
    sub.set_defaults(run=command_selftest)
    sub = commands.add_parser("build-plugin")
    sub.add_argument("worktree")
    sub.add_argument("game")
    sub.set_defaults(run=command_build_plugin)
    options = parser.parse_args()
    raise_priority()
    try:
        return options.run(options)
    except SetupError as error:
        print("SETUP ERROR: %s" % error)
        return SETUP


if __name__ == "__main__":
    sys.exit(main())
