# Play-test harness

`playtest` runs a script of goals against a local macOS build of Pikmin or Pikmin 2. The window stays hidden, the sound stays off, and a failsafe stops the run within seconds when the script gets nowhere. The game source is not changed: a library goes into the process at start and replaces the SDL calls.

Set `PLAYTEST_HOME` to a folder for runs, save fixtures and locks. Run `selftest` once on a new Mac, before you trust a result.

```
playtest selftest                                  # provokes the failsafes on real runs, up to 2 minutes for each game
playtest list                                      # scenarios and save fixtures
playtest run p1/smoke --worktree s3 --repeat 2     # a scenario by name or by path, on the build of a worktree
playtest state p1 "goto stage=forest day=5" --then "squad red 20 flower"
playtest state p1 "help"  --until "scene == 'title'"   # the commands of the game's plugin, in verdict.json
playtest state p2 "state cave_wfg squad=red:40" --save day14   # Pikmin 2, see p2/README.md
playtest state p1 --map dew                        # a map editor template, or a path to a map.json
```

Exit codes: 0 pass, 1 expectation failed, 3 failsafe, 4 crash, 5 setup error. `verdict.json` in the run folder has the reason, the last 20 states, the inputs and the crash with function names. `sheet.png` shows the last 6 pictures. Look at the captures: a pass only proves the conditions that the script checks.

## Options

| Option | Effect |
|---|---|
| `--set KEY=VALUE` | line in the run's `pikmin_settings.conf`. A key that the build does not contain is refused |
| `--env NAME=VALUE` | environment variable of the game |
| `--assets-patch DIR` | files in DIR replace those of the game data, for this run only. An empty file `NAME.hide` takes NAME away |
| `--force-msaa N` | window with N samples, as when the driver forces antialiasing |
| `--log-ignore REGEX` | F11 accepts these log lines. Use it to see what the player sees behind a known error |
| `--pads N`, `--map`, `--speed N` | controllers, custom map, at most N times real time (default 4, 0 for no limit) |

## Scenarios

A scenario is JSON (`p1/scenarios/`), or Python with `SCENARIO` and `play(game)`, where each step is a call: `game.press("A", until="...")`. Keys: `game`, `save`, `steps`, `settings`, `env`, `assets`, `msaa`, `map`, `players`, `args`, `pads`, `limits`, `log_never`, `log_ignore`, `boot`, `speed`, `clock`, `swap_every`.

| Step | Meaning |
|---|---|
| `{"press": "A", "until": "ui == 'files'", "times": 3}` | presses until the condition holds. Also `B+L`, `key:Return`, `mouse:left` |
| `{"walk_to": [x, z], "tolerance": 20}` | steers the captain, with one sidestep at a wall |
| `{"hold": {"stick": [0, 1], "buttons": "B"}, "seconds": 2}` | holds input. Also `cstick`, `triggers`, `until` |
| `command`, `wait_until`, `expect` (`within`), `wait` | plugin command, conditions, pause of at most 5 s |
| `capture`, `log_expect`, `log_never` | named picture with its state, log checks |
| `click`, `point`, `wheel`, `type`, `pads`, `speed` | mouse at `[0..1, 0..1]`, text, number of controllers, speed |

Every step also takes `deadline`, `limits`, `when`, `note` and `pad` (2 is the second captain). Conditions read the state, for example `captain.x > 100 and pikmin.squad >= 20`, `near(x, z, radius)`, `changed('ui')`, `log('regex')`.

## Failsafes

Limits count play time, not wall time, so a busy Mac does not trip them. A scenario can raise a limit up to the maximum and cannot switch it off.

| ID | Stops the run when | Default | Maximum |
|---|---|---|---|
| F1 | sound would leave through anything but SDL's dummy driver | at once | |
| F2 | a window becomes visible | at once | |
| F3 | the picture is black or one flat colour | 4 s, 12 s at boot and in loads | 12 s, 30 s |
| F4 | picture and state, or the simulation, stand still in play | 5 s | 20 s |
| F5 | the stick is held and the captain moves less than 15 units | 1.5 s, one sidestep, 1.5 s | 6 s |
| F6 | the same cycle of scene, window and movie comes again | 3 times | 8 |
| F7 | the same input has no effect | 3 times | 10 |
| F8 | a step passes its deadline or its number of presses | 5 to 20 s for each step type | 30 s |
| F9 | the whole run is too long | 120 s, 300 s of wall time | 300 s |
| F10 | the game presents no frame (writes `hang.sample.txt`) | 4 s | 20 s |
| F11 | a log line repeats, or reports a panic, an assertion or a GL error | 200 times, at once | 2000 |
| F12 | nothing gets ahead in play: no step done, captain, squad and window the same | 10 s | 30 s |

## Known gaps

- macOS only, and only builds that load SDL2 as a library.
- Sound is never checked. Frame rates in the telemetry say nothing about real speed.
- `goto` starts a new story or loads a slot. It does not set collected ship parts, and it cannot start Challenge Mode or VS.
- After `goto`, an hour that `sun` skips is missing in the population graph. `p1/results` goes hour by hour for that reason.
- `walk_to` goes in a straight line and does not find a way around walls.
- F12 watches only play. A script that is lost in menus is stopped by F6, F7 or F8, after 30 s at the latest.
- The logic of the failsafes has no unit tests. `selftest` proves it in the game.
