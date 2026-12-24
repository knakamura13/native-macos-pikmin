# Pikmin 2 play-test plugin

The plugin puts a local Pikmin 2 build into a chosen state and reports what the game is doing. The play-test runner loads it into the
hidden, muted game. `goto` moves through the game's own states, so no menu presses have to be timed.

```text
playtest run p2/scenarios/smoke.json [--worktree s6]
playtest state p2 "state cave_wfg squad=red:40" --until "job.status == 'done'" --save day14
playtest selftest p2
```

`state` needs that `--until`, because its default only knows Pikmin 1's end of a `goto`. A run takes 4 to 10 seconds of wall clock.

## Scenarios

| File in `scenarios/` | What it shows |
|---|---|
| `smoke` | Awakening Wood on day 5 with 40 red and 20 blue Pikmin, then a walk of 300 units |
| `piklopedia`, `treasure_hoard` | a Piklopedia with exactly three creatures, the list of treasures |
| `cave`, `geyser` | White Flower Garden floor 1, last floor of Hole of Beasts |
| `waterwraith` | Submerged Castle floor 1, the Waterwraith falls and the squad stands beside it |
| `battle`, `battle_custom` | 2-Player Battle, the same with two custom captains. The second crashes a build without the custom captain fix |
| `doomsday_hard` | Hard file, Wistful Wild, 80 purple Pikmin at the Doomsday Apparatus |
| `sunset` | late in the day, then the day end |

## Named states

Each state is one command. Words after the name are added to it: `state cave_wfg floor=3 slot=2`.

| State | Where it ends |
|---|---|
| `title`, `title_menu`, `options` | title screen, title menu, options |
| `captains`, `file_select` | the port's Captains screen, file select |
| `new_game` | day 1 after the crash landing |
| `area_map` | area map of the save |
| `piklopedia`, `treasure_hoard` | Piklopedia with enemies, Piklopedia with treasures |
| `valley_of_repose`, `awakening_wood`, `perplexing_pool`, `wistful_wild` | the area with 50 flower Pikmin |
| `late_day` | Awakening Wood late in the day, before the sunset warning |
| `cave_first`, `cave_wfg`, `cave_hob` | first floor of Emergence Cave, White Flower Garden, Hole of Beasts |
| `cave_last` | last floor of Hole of Beasts with its geyser |
| `waterwraith` | first floor of Submerged Castle |
| `vs_select`, `battle` | stage select of 2-Player Battle, battle on stage 1 |
| `challenge_select`, `challenge` | stage select of Challenge Mode, challenge on stage 1 |

## goto

`goto` returns at once and works over many frames. Wait until `job.status` is `done`. When it is `failed`, `job.note` says why.

```text
goto stage=awakening_wood day=5 squad=red:40:flower,blue:20 sun=0.3 at=-1200,800
goto cave=white_flower_garden floor=3
goto cave=hole_of_beasts floor=last squad=red:50:flower
goto piklopedia creatures=red_bulborb,honeywisp
goto battle stage_no=2
goto challenge stage_no=5 players=2
```

| Word | Meaning | Default |
|---|---|---|
| `stage=` | `valley_of_repose`, `awakening_wood`, `perplexing_pool`, `wistful_wild` | |
| `cave=` | a cave name or its game id, for example `f_02` | |
| `floor=` | 1 up to the last floor, or `last` | 1 |
| `day=` | day number | day of the save |
| `squad=` | `colour:count:leaf`, `bud` or `flower`, separated by commas | nobody on a stage, the squad of the save in a cave |
| `sun=` | 0 (morning) to 1 (sunset), stages only | morning |
| `hard=` | 1 or 0, the difficulty of the running file | as in the save |
| `creatures=` | the only creatures that the Piklopedia lists, `piklopedia` only | as in the save |
| `at=` | x and z of the captain | landing site |
| `slot=` | file 1, 2 or 3 of the memory card, or `dev` | the used file with the latest day |
| `stage_no=` | stage of a battle or challenge, from 1 | 1 |
| `players=` | 1 or 2, challenge only | 1 |
| `skip=0` | watch the cutscenes on the way | skip them |

`slot=dev` needs no save file. It opens all areas, all Onions and all colours, marks every cutscene as seen and stores 100 Pikmin of each
colour. When neither the save nor the command gives a squad for a cave, 20 flower Pikmin of each colour go in.

`cancel` drops the running `goto`.

## Commands in a running stage or cave

A command that comes too early answers "not yet" (`PT_RETRY`), and the runner asks again.

| Command | What it does |
|---|---|
| `squad red 40 flower`, `squad red:40:flower,blue:20` | replaces the squad |
| `squad add ...`, `squad none`, `squad call` | adds to it, sends it home, makes every Pikmin on the field follow |
| `teleport <x> <z> [alone]` | moves the captain and the squad to the ground at x, z |
| `near <thing> [#n] [dist=60]` | moves the captain and the squad beside an object and turns him to it, `#2` is the second nearest. Press L to turn the camera |
| `find [thing] [n=8]` | lists objects as JSON, nearest first |
| `watch <thing> [#n]`, `watch off` | reports one object in telemetry as `watch` |
| `kill_nearest`, `kill <thing>`, `hurt <thing> <damage>` | damages an enemy or a gate |
| `spawn <enemy> [dist=150]` | creates an enemy. The map must have its kind loaded and a free place for it. A refusal lists the free kinds |
| `spawn pellet <colour> <1, 5, 10 or 20>`, `spawn treasure <name>` | creates a pellet, or a treasure whose model this map has loaded |
| `collect` | sends the nearest loose treasure to the ship or the pod |
| `waterwraith <seconds>` | sets when the Waterwraith falls |
| `sun <0..1>`, `end_day` | moves the sun, ends the day |
| `health <points>` | sets the health of the captain |
| `set day`, `set pokos`, `set spicy`, `set bitter`, `set stored <colour>` | sets the number that follows |
| `unlock <what>` | `areas`, `onions`, `sprays`, `kit`, `captains`, `cutscenes`, `piklopedia`, `treasures` or `all` |
| `open pause`, `open onion <colour>`, `open ship` | opens that menu |
| `open cave [name]`, `open hole`, `open geyser` | goes there and opens the prompt |
| `captain` | switches the captain |
| `skip` | skips the running cutscene |
| `pack <name> <RRGGBB>` | writes a custom captain, a box of that colour, into the run's own folder. Send it before `goto` and choose it with the settings `p2Captain1Id` and `p2Captain2Id` |
| `menu a`, `menu down`, `menu f1` and so on | presses a button in a menu that the port draws |

A thing is a name, such as `red bulborb` or `emergence cave`, or one of these classes:

```text
enemy plant treasure kit_item pellet carcass gate electric_gate cave hole geyser clog bridge bag onion ship pod sprout
```

`unlock` changes the running game only. The change reaches the scratch save when the game saves. `unlock all` leaves out `treasures`,
because the game ends when every treasure is found.

## Telemetry

| Field | Meaning |
|---|---|
| `scene`, `ui`, `ui_sel`, `movie` | where the game is, the open window, its chosen row, the running cutscene |
| `loading`, `control`, `paused` | a load or fade runs, the captain obeys the stick, the game is paused |
| `day`, `sun`, `course`, `cave`, `floor`, `floors` | place and time |
| `captain`, `partner`, `cam`, `cursor` | position, health and state |
| `pikmin` | `squad`, `field`, the field by colour, `squad_by_colour` |
| `save` | `pokos`, `treasures`, `stored`, `hard`, `debt_paid`, `areas_open` |
| `vs`, `watch`, `job` | battle or challenge, the watched object, the running `goto` |

## Known gaps

- Never tried in the game: `menu`, `spawn treasure`, `skip`, `skip=0`, `players=2`, `goto resume`, `bonus` and `high_score`.
- The first fall of the Waterwraith plays a cutscene with a text. Send `unlock cutscenes` first, or press A.
- Submerged Castle starts in water, so every colour but blue leaves the squad there.
- The disc's own names are used for treasures. The Doomsday Apparatus is `yoyo_yellow`.
- The achievement banner of the port stays in the pictures, because each run starts without achievements.
