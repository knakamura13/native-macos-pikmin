// Entry points of the Pikmin 2 play-test plugin.
// Interface: tools/playtest/core/playtest_plugin.h. Commands: README.md here.
#include "p2_common.h"

#include <unistd.h>

#include "Game/MemoryCard/Mgr.h"
#include "JSystem/JUtility/JUTVideo.h"
#include "System.h"

extern "C" void pc_sched_host_begin(void);
extern "C" void pc_sched_host_end(void);
extern unsigned long gFrames;

// The swap runs with the emulated thread turn given away. Take it back, so no
// loader or audio thread runs while game objects are read or changed.
struct Turn {
	Turn() { pc_sched_host_end(); }
	~Turn() { pc_sched_host_begin(); }
};

// True while the plugin is at work. Leaving a game state can present frames of
// its own (the file select's forceQuit does), and those call the plugin again.
static bool gInside = false;
struct Inside {
	Inside() { gInside = true; }
	~Inside() { gInside = false; }
};

// ---------------------------------------------------------------------- loaders
//
// The game thread keeps the turn except while it sleeps, and the core's virtual
// clock makes those sleeps free. A loader thread would get a sliver of each
// frame and one stage would take thousands of frames. So while a load is
// pending, the game thread steps aside for real time, in short slices.

static const int kLoaderSlices = 200; // of 1 ms, far below the hang limit (F10)
static bool gFastLoads         = true;

static bool loadersBusy()
{
	if (sys->mDvdThread && sys->dvdLoadSyncAllNoBlock() > 0) return true;
	return sys->mCardMgr && !sys->mCardMgr->isSaveInvalid(); // the game's name for "card thread idle"
}

static void letLoadersWork()
{
	// System::construct makes the game flow last. Before that, the pointers to
	// the loader and card threads are not set, not even to null.
	if (!gFastLoads || !sys || !sys->mGameFlow) return;
	for (int i = 0; i < kLoaderSlices && loadersBusy(); i++) {
		pc_sched_host_begin();
		usleep(1000);
		pc_sched_host_end();
	}
}

// ----------------------------------------------------------------- entry points

extern "C" PT_EXPORT int pt_telemetry(char* out, size_t cap)
{
	if (!out || cap < 64) return 0;
	static char sLast[16384];
	if (gInside) {
		gFrames++;
		return snprintf(out, cap, "%s", sLast[0] ? sLast : "{}");
	}
	Inside inside;
	Turn turn;
	gFrames++;
	// On the virtual clock the first field after JUTVideo's constructor is 0
	// ticks long, and JFWDisplay::calcCombinationRatio would add 0 forever.
	// 670000 is the constructor's own start value.
	if (sys && JUTVideo::sVideoInterval == 0) JUTVideo::sVideoInterval = 670000;
	letLoadersWork();
	jobTick(where());
	const Where at = where(); // the job may have changed the state
	Json json(out, cap);
	json.raw("{");
	worldTelemetry(json, at);
	watchTelemetry(json, at);
	jobTelemetry(json);
	json.raw("}");
	if (json.mLen >= cap) {
		snprintf(out, cap, "{\"error\":\"telemetry needs %zu bytes\"}", json.mLen);
		return (int)strlen(out);
	}
	snprintf(sLast, sizeof(sLast), "%s", out);
	return (int)json.mLen;
}

extern "C" PT_EXPORT int pt_command(const char* line, char* replyText, size_t cap)
{
	Reply reply = { replyText, cap };
	if (cap) replyText[0] = 0;
	const Args args(line);
	const char* cmd = args.word(0);
	if (!cmd) return reply.error("empty command");

	if (gInside) return reply.retry("a state change is running");
	Inside inside;
	Turn turn;
	if (strcasecmp(cmd, "help") == 0) {
		const int used
		    = snprintf(replyText, cap,
		               "goto stage=<area> [day=<n>] [squad=red:40:flower,blue:20] [sun=<0..1>] [at=<x>,<z>] [slot=1|2|3|dev]\n"
		               "goto cave=<cave> [floor=<n>|last] [squad=...] [slot=...]\n"
		               "goto title|title_menu|options|bonus|high_score|captains|file_select|resume|new_game|map|piklopedia|treasure_hoard\n"
		               "goto vs_select|battle|challenge_select|challenge [stage_no=<n>] [players=1|2]\n"
		               "every goto also takes skip=0 to watch the cutscenes on the way\n"
		               "cancel  # drop the running goto\n%s",
		               actionHelp());
		if (used > 0 && (size_t)used < cap) listStates(replyText + used, cap - used);
		return PT_OK;
	}
	if (strcasecmp(cmd, "goto") == 0) return jobStart(args, reply);
	if (strcasecmp(cmd, "state") == 0) return runState(args, reply);
	if (strcasecmp(cmd, "cancel") == 0) {
		if (!jobActive()) return reply.ok("no job was running");
		jobCancel("cancelled");
		return reply.ok("cancelled");
	}
	if (strcasecmp(cmd, "loads") == 0) {
		if (!args.has("fast") && !args.has("slow")) return reply.error("loads fast|slow");
		gFastLoads = args.has("fast");
		return reply.ok("loads are %s", gFastLoads ? "fast" : "slow");
	}
	return runAction(args, reply, where());
}
