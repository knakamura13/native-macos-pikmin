// Entry points of the Pikmin 2 play-test plugin and the game speed.
// Interface: tools/playtest/core/playtest_plugin.h. Commands: README.md here.
#include "p2_common.h"

#include "JSystem/JFramework/JFWDisplay.h"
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

// ------------------------------------------------------------------------ speed
//
// Two waits set the pace: VIWaitForRetrace reads the text of PIKMIN_FPS every
// frame, and JFWDisplay sleeps mTickRate per frame. The time step of a frame
// stays the same, so the simulation is the same, only sooner.

static float gSpeed          = 1.0f;
static char* gFpsText        = nullptr;
static u32 gTickRateSet      = 0;
static u32 gTickRateOriginal = 0;
static const int kFpsTextLen = 12;

static void speedInit()
{
	static bool sDone = false;
	if (sDone) return;
	sDone = true;
	// The game looks the variable up once, after the first presented frame,
	// and keeps the pointer. Its text is rewritten in place later.
	const char* given = getenv("PIKMIN_FPS");
	if (!given || strlen(given) != (size_t)kFpsTextLen) setenv("PIKMIN_FPS", "60.000000000", 1);
	gFpsText = getenv("PIKMIN_FPS");
}

bool setSpeed(float factor)
{
	if (!(factor == 0.0f || (factor >= 0.1f && factor <= 50.0f))) return false;
	gSpeed = factor;
	speedTick();
	return true;
}

float currentSpeed() { return gSpeed; }

void speedTick()
{
	speedInit();
	if (gFpsText) {
		char text[kFpsTextLen + 8];
		snprintf(text, sizeof(text), "%012.6f", 60.0f * gSpeed); // 0 switches the pacing off
		memcpy(gFpsText, text, kFpsTextLen);
	}
	JFWDisplay* display = sys ? sys->mDisplay : nullptr;
	if (!display) return;
	// setFrameRate writes a new rate whenever a screen changes.
	if (display->mTickRate != gTickRateSet) gTickRateOriginal = display->mTickRate;
	if (gTickRateOriginal == 0) return; // 0 would wait for a video message that never comes
	u32 rate = gSpeed == 0.0f ? 1u : (u32)(gTickRateOriginal / gSpeed);
	if (rate == 0) rate = 1;
	display->mTickRate = gTickRateSet = rate;
}

// ----------------------------------------------------------------- entry points

extern "C" PT_EXPORT int pt_telemetry(char* out, size_t cap)
{
	if (!out || cap < 64) return 0;
	Turn turn;
	gFrames++;
	jobTick(where());
	speedTick();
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
	return (int)json.mLen;
}

extern "C" PT_EXPORT int pt_command(const char* line, char* replyText, size_t cap)
{
	Reply reply = { replyText, cap };
	if (cap) replyText[0] = 0;
	const Args args(line);
	const char* cmd = args.word(0);
	if (!cmd) return reply.error("empty command");

	Turn turn;
	if (strcasecmp(cmd, "help") == 0) {
		const int used
		    = snprintf(replyText, cap,
		               "goto stage=<area> [day=<n>] [squad=red:40:flower,blue:20] [sun=<0..1>] [at=<x>,<z>] [save=1|2|3|dev]\n"
		               "goto cave=<cave> [floor=<n>|last] [squad=...] [save=...]\n"
		               "goto title|title_menu|options|bonus|high_score|captains|file_select|resume|new_game|map|piklopedia|treasure_hoard\n"
		               "goto vs_select|battle|challenge_select|challenge [stage_no=<n>] [players=1|2]\n"
		               "every goto also takes skip=0 (watch the cutscenes) and speed=<factor> (pace on the way, default 4)\n"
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
	return runAction(args, reply, where());
}
