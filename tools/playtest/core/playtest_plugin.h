// Interface between the play-test core (tools/playtest/core) and a game plugin
// (tools/playtest/p1, tools/playtest/p2).
//
// A plugin is one dylib per game and worktree. tools/playtest/build_plugin.sh
// compiles every *.cpp of tools/playtest/<game>/ with the defines and include
// paths of that worktree's own CMake build tree, so game structs have the same
// layout as in the binary under test. Undefined symbols are looked up in the
// running game (-undefined dynamic_lookup); the script lists the ones the
// binary does not export. Use dlsym(RTLD_MAIN_ONLY, "...") for optional ones.
//
//   tools/playtest/build_plugin.sh <worktree> <p1|p2>     prints the dylib path
//
// The core loads the plugin with dlopen after the game started and calls it on
// the thread that calls SDL_GL_SwapWindow, right after a frame was presented.
//   - Pikmin 1: that is the game thread. Reading and writing game state is safe.
//   - Pikmin 2: the swap runs between pc_sched_host_begin() and
//     pc_sched_host_end(), so another emulated thread may be running. The
//     plugin must take the turn back around its work: call
//     pc_sched_host_end(), work, then pc_sched_host_begin().
// A plugin never blocks, never sleeps, never presents a frame, and never
// follows a pointer to a manager that the game has not created.
#ifndef PLAYTEST_PLUGIN_H
#define PLAYTEST_PLUGIN_H

#include <stddef.h>

#define PT_PLUGIN_ABI 1

// Return codes of pt_command.
#define PT_OK    0 // done, or accepted when the effect needs some frames (telemetry shows it)
#define PT_ERROR 1 // refused, the reason is in reply; the scenario step fails at once
#define PT_RETRY 2 // not possible in the current state yet; the runner asks again until the step deadline

#ifdef __cplusplus
extern "C" {
#endif

#define PT_EXPORT __attribute__((visibility("default")))

// Writes one JSON object with the current state, NUL terminated, and returns
// its length (0 or less: no telemetry this frame). Called once for every
// presented frame, so it is also the place for work that spans frames.
//
// Keys. Use null when the state does not exist yet. Extra keys are welcome:
// scenario conditions can read any path ("captain.state", "pikmin.red").
//
//   "tick"     int     game simulation steps so far. The watchdog measures game
//                      time with it, so it must stand still when the game does.
//   "scene"    string  boot, title, file_select, map_select, gameplay, results,
//                      cave, movie, captains_screen, pause, onion_menu, ...
//   "scene_raw" string section and state ids as the game has them (free form)
//   "loading"  bool    a load or a fade runs, a black picture is normal now
//   "control"  bool    the captain obeys the stick right now
//   "day"      int     1 based
//   "stage"    string  Pikmin 1: practice, forest, cave, yakushima, last. Pikmin 2: "course", "floor"
//   "sun"      number  0 (day starts) to 1 (day ends)
//   "paused"   bool
//   "movie"    string  name of the running cutscene
//   "ui"       string  open window, dialog or menu
//   "ui_sel"   any     selected row or page of that ui, changes when input lands
//   "captain"  {"x","y","z","facing","hp","state"}
//   "cam"      {"fwd":[x,z],"right":[x,z]} unit vectors on the ground: where the
//              captain walks for stick up and for stick right
//   "pikmin"   {"squad","field","red","yellow","blue","purple","white",...}
//   "cursor"   [x,y,z]
PT_EXPORT int pt_telemetry(char* json, size_t cap);

// Runs one command line, for example "teleport 120 -340". Always fills reply.
// "help" replies with one command per line. Commands that both games share use
// the same words:
//   teleport <x> <z>             captain and squad
//   squad <colour> <count> [leaf|bud|flower]
//   kill_nearest
//   sun <0..1>
//   goto [day=<n>] [stage=<name>] ...
//   state <name>                 named states for `playtest state`
PT_EXPORT int pt_command(const char* cmd, char* reply, size_t cap);

#ifdef __cplusplus
}
#endif

#endif // PLAYTEST_PLUGIN_H
