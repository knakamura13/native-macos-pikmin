// Play-test plugin for Pikmin 1. See core/playtest_plugin.h for the interface.
//
// Runs on the game thread between two frames. The game also presents frames from inside a load, when
// managers are half built, so everything beyond the section ids is skipped while loading() is true.
#include "playtest_plugin.h"
#include "pt_symbols.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <typeinfo>

#include "CPlate.h"
#include "Camera.h"
#include "FlowController.h"
#include "GameCoreSection.h"
#include "GameStat.h"
#include "Generator.h"
#include "GoalItem.h"
#include "ItemMgr.h"
#include "MapMgr.h"
#include "MemoryCard.h"
#include "MoviePlayer.h"
#include "Navi.h"
#include "NaviMgr.h"
#include "NaviState.h"
#include "Piki.h"
#include "PikiMgr.h"
#include "PlayerState.h"
#include "Section.h"
#include "gameflow.h"
#include "jaudio/piki_scene.h"
#include "pc_coop.h"
#include "pc_window.h"
#include "settings/pc_settings.h"
#include "system.h"
#include "teki.h"
#include "zen/DrawCM.h"
#include "zen/DrawContainer.h"
#include "zen/DrawFinalResult.h"
#include "zen/DrawMenu.h"
#include "zen/DrawWorldMap.h"
#include "zen/ogFileChkSel.h"
#include "zen/ogFileSelect.h"
#include "zen/ogMenu.h"
#include "zen/ogMessage.h"
#include "zen/ogPause.h"
#include "zen/ogResult.h"
#include "zen/ogSave.h"
#include "zen/ogTitle.h"
#include "zen/ogTutorial.h"

namespace {

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------

const char* const kStages[]  = { "practice", "forest", "cave", "yakushima", "last" };
const char* const kColours[] = { "blue", "red", "yellow" };
const char* const kHappa[]   = { "leaf", "bud", "flower" };
const char* const kNaviStates[] = { "walk", "throw", "throw_wait", "gather", "release", "pluck", "pluck_adjust", "pressed", "flick", "funbari",
	                                "rope", "rope_exit", "container", "ufo", "ufo_access", "parts_access", "pick", "idle", "stuck", "bury",
	                                "geyser", "demo_wait", "demo_inf", "starting", "pellet", "demo_sunset", "sow", "water", "attack", "dead",
	                                "push", "push_piki", "lock", "piki_zero", "clear", "iroiro" };

struct MovieName { int id; const char* name; };
const MovieName kMovies[] = {
	{ 1, "opening_1" }, { 2, "opening_2" }, { 3, "wake_up" }, { 4, "find_red_onion" }, { 5, "find_yellow_onion" }, { 6, "find_blue_onion" },
	{ 7, "first_sprout" }, { 8, "wait_first_sprout" }, { 9, "meet_red" }, { 10, "meet_yellow" }, { 11, "meet_blue" }, { 14, "first_pellet" },
	{ 15, "push_first_box" }, { 16, "discover_engine" }, { 17, "ship_upgrade" }, { 18, "ship_upgrade" }, { 19, "ship_upgrade" },
	{ 20, "collect_first_part" }, { 21, "collect_part" }, { 22, "collect_part" }, { 23, "collect_part" }, { 25, "ship_upgrade" },
	{ 26, "ship_upgrade" }, { 28, "day_end" }, { 29, "day_end" }, { 30, "day_end" }, { 31, "day_end" }, { 32, "challenge_day_end" },
	{ 33, "challenge_day_end" }, { 34, "challenge_day_end" }, { 35, "challenge_day_end" }, { 36, "day_results" }, { 40, "landing" },
	{ 41, "landing" }, { 42, "landing" }, { 43, "landing" }, { 44, "pikmin_in_onion" }, { 45, "pikmin_in_onion" }, { 46, "extinction" },
	{ 47, "extinction_day_end" }, { 48, "extinction_day_end" }, { 49, "extinction_day_end" }, { 50, "extinction_day_end" }, { 51, "olimar_down" },
	{ 52, "olimar_down_day_end" }, { 53, "olimar_down_day_end" }, { 54, "olimar_down_day_end" }, { 55, "olimar_down_day_end" }, { 56, "take_off" },
	{ 57, "take_off" }, { 58, "take_off" }, { 59, "take_off" }, { 68, "yellow_with_bomb" }, { 69, "bad_ending" }, { 70, "bad_ending" },
	{ 71, "bad_ending" }, { 72, "bad_ending" }, { 73, "bad_ending_fail" }, { 74, "bad_ending_olimin" }, { 75, "good_ending_wave" },
	{ 76, "good_ending_onions" }, { 77, "ending_space" }, { 78, "collect_radar" }, { 79, "collect_part" }, { 84, "day_end_red_onion" },
	{ 85, "day_end_yellow_onion" }, { 86, "day_end_blue_onion" }, { 87, "day_end" }, { 88, "challenge_day_end" }, { 109, "take_off" },
	{ 113, "good_ending_take_off" }, { 114, "neutral_ending_leave" },
};

int find_name(const char* const* names, int count, const char* name)
{
	for (int i = 0; i < count; i++) if (strcmp(names[i], name) == 0) return i;
	return -1;
}

// ---------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------

struct Json {
	char* text;
	size_t cap, n = 0;
	bool first = true;

	Json(char* t, size_t c) : text(t), cap(c) { raw("{"); }
	void raw(const char* format, ...) __attribute__((format(printf, 2, 3)))
	{
		if (n + 1 >= cap) return;
		va_list args;
		va_start(args, format);
		const int written = vsnprintf(text + n, cap - n, format, args);
		va_end(args);
		if (written > 0) n = n + (size_t)written < cap ? n + (size_t)written : cap - 1;
	}
	void key(const char* name) { raw(first ? "\"%s\":" : ",\"%s\":", name); first = false; }
	void number(const char* name, double value) { key(name); if (isfinite(value)) raw("%.3f", value); else raw("null"); }
	void integer(const char* name, long value) { key(name); raw("%ld", value); }
	void boolean(const char* name, bool value) { key(name); raw(value ? "true" : "false"); }
	void null(const char* name) { key(name); raw("null"); }
	void string(const char* name, const char* value)
	{
		if (!value) return null(name);
		key(name);
		raw("\"");
		for (; *value; value++) {
			const unsigned char c = (unsigned char)*value;
			if (c == '"' || c == '\\') raw("\\%c", c);
			else if (c < 0x20 || c >= 0x7F) raw("\\u%04x", c); // the game's text is Latin-1
			else raw("%c", c);
		}
		raw("\"");
	}
	void open(const char* name) { key(name); raw("{"); first = true; }
	void close() { raw("}"); first = false; }
};

// ---------------------------------------------------------------------------
// Where the game is
// ---------------------------------------------------------------------------

bool loading() { return !gsys || gsys->mIsLoadingActive || gsys->mSoftResetPending; }

const char* type_name(const std::type_info& type)
{
	const char* name = type.name();
	while (*name == '*' || (*name >= '0' && *name <= '9')) name++;
	return name;
}

// The setup section below OnePlayerSection does the work, for example NewPikiGameSetupSection.
CoreNode* find_node(CoreNode* node, const char* name, int depth = 4)
{
	for (; node && depth > 0; node = node->mNext) {
		if (strcmp(type_name(typeid(*node)), name) == 0) return node;
		if (CoreNode* found = find_node(node->mChild, name, depth - 1)) return found;
	}
	return nullptr;
}

BaseGameSection* game_setup()
{
	if (loading() || gameflow.mCurrGameSectionID != SECTION_OnePlayer || !gameflow.mGameSection) return nullptr;
	return static_cast<BaseGameSection*>(static_cast<Node*>(find_node(gameflow.mGameSection->mChild, "NewPikiGameSetupSection")));
}

const char* mode_name(BaseGameSection* setup) { return setup && setup->mCurrentModeState ? type_name(typeid(*setup->mCurrentModeState)) : nullptr; }
bool mode_is(BaseGameSection* setup, const char* name) { const char* mode = mode_name(setup); return mode && strcmp(mode, name) == 0; }

template <typename T> T* window(void** slot) { return slot ? *(T**)slot : nullptr; }

// File statics of the section files. Each is only valid while its own section runs.
struct Windows {
	void **title, **files, **map;                                  // titles.cpp, cardSelect.cpp, mapSelect.cpp
	void **core, **pause, **menu, **text;                          // newPikiGame.cpp, level
	void **challenge, **result, **total;                           // newPikiGame.cpp, day end
	Windows()
	{
		const char* running = "__ZN16RunningModeState6updateERj";
		const char* render  = "__ZN16RunningModeState10postRenderER8Graphics";
		const char* dayOver = "__ZN16DayOverModeState6updateERj";
		title     = pt_static_this("__ZN17TitleSetupSection6updateEv", "__ZN3zen13ogScrTitleMgr6updateEP10Controller");
		files     = pt_static_this("__ZN22CardSelectSetupSection4drawER8Graphics", "__ZN3zen18ogScrFileChkSelMgr6updateEP10ControllerR13CardQuickInfo");
		map       = pt_static_this("__ZN21MapSelectSetupSection6updateEv", "__ZN3zen12DrawWorldMap6updateEP10Controller");
		core      = pt_static_this(running, "__ZN15GameCoreSection11forceDayEndEv");
		pause     = pt_static_this(running, "__ZN3zen13ogScrPauseMgr6updateEP10Controller");
		text      = pt_static_this(render, "__ZN3zen16ogScrTutorialMgr4drawER8Graphics");
		menu      = pt_static_this(render, "__ZN3zen12ogScrMenuMgr4drawER8Graphics");
		challenge = pt_static_this(dayOver, "__ZN3zen12DrawCMresult6updateEP10Controller");
		result    = pt_static_this(dayOver, "__ZN3zen14ogScrResultMgr6updateEP10Controller");
		total     = pt_static_this(dayOver, "__ZN3zen15DrawFinalResult6updateEP10Controller");
		const struct { const char* name; void** slot; } all[] = { { "title", title }, { "files", files }, { "map", map }, { "core", core }, { "pause", pause },
			                                                      { "text", text }, { "menu", menu }, { "challenge", challenge }, { "result", result },
			                                                      { "total", total } };
		for (const auto& window : all) if (!window.slot) printf("[playtest] p1: the %s window was not found in this binary\n", window.name);
	}
};
Windows& windows() { static Windows found; return found; }

// Private members, read through explicit instantiation, which may name them.
template <typename Tag, typename Tag::type M> struct Expose { friend typename Tag::type member(Tag) { return M; } };
#define PT_EXPOSE(tag, owner, declaration, name) \
	struct tag { typedef declaration; friend type member(tag); }; \
	template struct Expose<tag, &owner::name>
PT_EXPOSE(PageStrings, zen::ogScrMessageMgr, char (zen::ogScrMessageMgr::*type)[20][0x400], mFormattedDisplayStrings);
PT_EXPOSE(PageNumber, zen::ogScrMessageMgr, s16 zen::ogScrMessageMgr::*type, mCurrPageNum);
PT_EXPOSE(PanesInUse, zen::ogScrMessageMgr, s16 zen::ogScrMessageMgr::*type, mActivePaneCount);
PT_EXPOSE(TitleState, zen::ogScrTitleMgr, zen::ogScrTitleMgr::TitleStatus zen::ogScrTitleMgr::*type, mStatus);
PT_EXPOSE(TitleMenu, zen::ogScrTitleMgr, zen::DrawMenu* zen::ogScrTitleMgr::*type, mMainMenu);
PT_EXPOSE(FileState, zen::ogScrFileSelectMgr, zen::ogScrFileSelectMgr::returnStatusFlag zen::ogScrFileSelectMgr::*type, mSelectState);
PT_EXPOSE(FileSlot, zen::ogScrFileSelectMgr, s16 zen::ogScrFileSelectMgr::*type, mCurrSlotIdx);
PT_EXPOSE(FileMode, zen::ogScrFileSelectMgr, zen::ogScrFileSelectMgr::FileOperateMode zen::ogScrFileSelectMgr::*type, mOperation);
PT_EXPOSE(FileQuestion, zen::ogScrFileSelectMgr, bool zen::ogScrFileSelectMgr::*type, mIsDataAnimating);
PT_EXPOSE(ResultSave, zen::ogScrResultMgr, zen::ogSaveMgr* zen::ogScrResultMgr::*type, mSaveMgr);
PT_EXPOSE(ResultState, zen::ogScrResultMgr, zen::ogScrResultMgr::returnStatusFlag zen::ogScrResultMgr::*type, mStatus);
PT_EXPOSE(MapMode, zen::DrawWorldMap, int zen::DrawWorldMap::*type, mCurrentMode);

struct TextWindow { int page; char text[2048]; };
bool read_text(TextWindow& out)
{
	zen::ogScrTutorialMgr* tutorial = window<zen::ogScrTutorialMgr>(windows().text);
	if (!tutorial || !tutorial->mMessageMgr) return false;
	zen::ogScrMessageMgr& message = *tutorial->mMessageMgr;
	out.page    = message.*member(PageNumber());
	out.text[0] = 0;
	size_t n = 0;
	const int panes = message.*member(PanesInUse());
	for (int pane = 0; pane < panes && pane < 20; pane++) {
		const char* line = (message.*member(PageStrings()))[pane];
		bool tag = false;
		if (n && n + 1 < sizeof(out.text)) out.text[n++] = ' ';
		for (int i = 0; i < 0x400 && line[i] && n + 1 < sizeof(out.text); i++) {
			// Control tags look like ESC XX[...]; they are colours, icons and waits.
			if (line[i] == 0x1B) tag = true;
			else if (tag) tag = line[i] != ']';
			else out.text[n++] = line[i] == '\n' ? ' ' : line[i];
		}
		out.text[n] = 0;
	}
	return true;
}

struct Place { const char *scene, *ui; long selection; };

const char* prompt_name()
{
	if (pc_settings_menu_is_open()) return "settings";
	if (pc_erased_notice_active()) return "erased_notice";
	if (pc_newgame_prompt_active()) return "new_game_prompt";
	if (pc_captain_prompt_active()) return "captain_prompt";
	if (pc_devassign_prompt_active()) return "controller_prompt";
	if (pc_playercount_prompt_active()) return "player_count_prompt";
	if (pc_speedrun_intro_active()) return "speedrun_intro";
	if (pc_randomizer_intro_active()) return "randomizer_intro";
	return nullptr;
}

const char* file_window(zen::ogScrFileChkSelMgr* files, long& selection)
{
	if (!files) return nullptr;
	const zen::ogScrFileSelectMgr* list = files->mFileSelectMgr;
	if (!list || list->*member(FileState()) == zen::ogScrFileSelectMgr::Inactive) return "card_check";
	selection = list->*member(FileSlot()) + 1;
	const zen::ogScrFileSelectMgr::FileOperateMode mode = list->*member(FileMode());
	if (list->*member(FileQuestion())) return mode == zen::ogScrFileSelectMgr::Delete ? "file_erase_question" : "file_copy_question";
	return mode == zen::ogScrFileSelectMgr::Copy ? "file_copy" : mode == zen::ogScrFileSelectMgr::Delete ? "file_erase" : "files";
}

Place title_place()
{
	Place at = { "title", nullptr, -1 };
	zen::ogScrTitleMgr* title = window<zen::ogScrTitleMgr>(windows().title);
	if (!title || title->*member(TitleState()) == zen::ogScrTitleMgr::STATUS_Null) return at;
	at.ui = "title_menu";
	if (const zen::DrawMenu* menu = title->*member(TitleMenu())) at.selection = const_cast<zen::DrawMenu*>(menu)->getSelectMenu();
	return at;
}

Place map_place()
{
	static const char* const kModes[] = { nullptr, "map_unlock", "map", "map_pause", "map_confirm", "diary", "diary", "diary", nullptr };
	Place at = { "map_select", nullptr, -1 };
	if (zen::DrawWorldMap* map = window<zen::DrawWorldMap>(windows().map)) {
		const int mode = map->*member(MapMode());
		if (mode >= 0 && mode < 9) at.ui = kModes[mode];
	}
	return at;
}

Place level_place(BaseGameSection* setup)
{
	Place at = { "gameplay", nullptr, -1 };
	if (mode_is(setup, "DayOverModeState")) {
		at.scene = "results";
		if (window<void>(windows().challenge)) at.ui = "challenge_result";
		else if (zen::ogScrResultMgr* result = window<zen::ogScrResultMgr>(windows().result)) {
			const zen::ogSaveMgr* save = result->*member(ResultSave());
			const int state            = result->*member(ResultState());
			if (state == zen::ogScrResultMgr::RESULT_DiaryMessage) at.ui = "day_diary";
			else if (state == zen::ogScrResultMgr::RESULT_Active) at.ui = save && save->mStatus != zen::ogSaveMgr::Inactive ? "day_result_save" : "day_result";
		}
		else if (window<void>(windows().total)) at.ui = "final_result";
		return at;
	}
	if (mode_is(setup, "MessageModeState")) at.scene = "game_over";
	Navi* navi                = naviMgr ? naviMgr->getNavi() : nullptr;
	zen::ogScrPauseMgr* pause = window<zen::ogScrPauseMgr>(windows().pause);
	if (gameflow.mIsTutorialTextActive) {
		at.ui = "text";
	} else if (navi && navi->getCurrState() && navi->getCurrState()->getID() == NAVISTATE_Container) {
		at.ui = "onion_menu";
	} else if (pause && pause->mIsActive && gameflow.mIsUIOverlayActive) {
		at.ui        = pause->mState == zen::ogScrPauseMgr::PAUSE_SunsetSubmenu ? "pause_sunset" : pause->mState == zen::ogScrPauseMgr::PAUSE_QuitGameSubmenu ? "pause_quit" : "pause";
		at.selection = pause->mMainMenu ? pause->mMainMenu->getSelectMenu() : -1;
	} else if (window<void>(windows().menu)) {
		at.ui = "map_menu"; // the Y menu: map, controls, area
	} else if (gameflow.mIsUIOverlayActive) {
		at.ui = "overlay";
	}
	return at;
}

Place place(BaseGameSection* setup)
{
	Place at = { "other", nullptr, -1 };
	const bool busy = loading();
	switch (gameflow.mCurrGameSectionID) {
	case SECTION_NinLogo: at.scene = "boot"; break;
	case SECTION_Titles: at = busy ? Place { "title", nullptr, -1 } : title_place(); break;
	case SECTION_MovSample: at.scene = "movie"; break;
	case SECTION_OnePlayer:
		switch (gameflow.mNextOnePlayerSectionID) {
		case ONEPLAYER_GameSetup: at.scene = "boot"; break;
		case ONEPLAYER_CardSelect:
			at.scene = "file_select";
			if (!busy) at.ui = file_window(window<zen::ogScrFileChkSelMgr>(windows().files), at.selection);
			break;
		case ONEPLAYER_IntroGame: at.scene = "intro"; break;
		case ONEPLAYER_MapSelect: at = busy ? Place { "map_select", nullptr, -1 } : map_place(); break;
		case ONEPLAYER_NewPikiGame: at = setup ? level_place(setup) : Place { "gameplay", nullptr, -1 }; break;
		case ONEPLAYER_GameExit: at.scene = "exit"; break;
		default: break;
		}
		break;
	default: break;
	}
	if (const char* prompt = prompt_name()) at.ui = prompt;
	return at;
}

const char* movie_name(char* buffer, size_t cap)
{
	MoviePlayer* player = gameflow.mMoviePlayer;
	if (!player || !player->mIsActive) return nullptr;
	const MovieInfo* info = static_cast<const MovieInfo*>(player->mPlayInfoList.mChild);
	const int id          = info ? (int)info->mMovieIndex : -1;
	for (const MovieName& movie : kMovies) if (movie.id == id) return movie.name;
	snprintf(buffer, cap, "demo_%d", id);
	return buffer;
}

Navi* captain(int player = 0)
{
	if (loading() || !naviMgr || (player && !pc_coop_active())) return nullptr;
	return player ? naviMgr->getNavi(player) : naviMgr->getNavi();
}

// Counted now, not taken from GameStat, which the game only refreshes from time to time.
struct Count { int squad = 0, field = 0, colour[PikiColorCount] = { 0, 0, 0 }, happa[PikiHappaCount] = { 0, 0, 0 }; };
Count count_pikmin(Navi* navi)
{
	Count count;
	Iterator it(pikiMgr);
	CI_LOOP(it)
	{
		Piki* piki = static_cast<Piki*>(*it);
		if (!piki->isAlive()) continue;
		count.field++;
		if (piki->mMode == PikiMode::FormationMode && piki->mNavi == navi) count.squad++;
		if (piki->mColor >= PikiMinColor && piki->mColor < PikiColorCount) count.colour[piki->mColor]++;
		if (piki->mHappa >= Leaf && piki->mHappa < PikiHappaCount) count.happa[piki->mHappa]++;
	}
	return count;
}

// The place of a captain, and the axes that his stick moves him along.
void captain_json(Json& json, Navi* navi, const char* name, const char* camera_name)
{
	const int state = navi->getCurrState()->getID();
	json.open(name);
	json.number("x", navi->mSRT.t.x);
	json.number("y", navi->mSRT.t.y);
	json.number("z", navi->mSRT.t.z);
	json.number("facing", navi->mFaceDirection);
	json.number("hp", navi->mHealth);
	json.string("state", state >= 0 && state < (int)(sizeof(kNaviStates) / sizeof(kNaviStates[0])) ? kNaviStates[state] : "?");
	json.close();
	if (const Camera* camera = navi->controlCamera()) {
		// The stick is turned by the camera's x axis (Navi::makeVelocity).
		const double x = camera->mViewXAxis.x, z = camera->mViewXAxis.z, n = sqrt(x * x + z * z);
		if (n > 0.001) {
			json.key(camera_name);
			json.raw("{\"right\":[%.4f,%.4f],\"fwd\":[%.4f,%.4f]}", x / n, z / n, z / n, -x / n);
		}
	}
}

double sun()
{
	const double start = gameflow.mParameters->mStartHour(), end = gameflow.mParameters->mEndHour();
	return (gameflow.mWorldClock.mTimeOfDay - start) / (end - start);
}

// ---------------------------------------------------------------------------
// goto: a section change like the game's own, with another destination. GameSetup builds the story tables
// when the title is left. The change it (or a level that ends) asks for is then redirected: the story is
// reset as the file select does it, a save or a new story is taken, and the wanted section starts.
// The file select itself is never built, so none of its prompts stay behind.
// ---------------------------------------------------------------------------

enum GotoPhase { GOTO_Idle, GOTO_Leave, GOTO_Redirect, GOTO_Arrive };
struct Goto {
	GotoPhase phase = GOTO_Idle;
	int section     = ONEPLAYER_NewPikiGame;
	int stage = -1, day = 0, slot = -1, onions = 7, stock = 20;
	bool tutorials  = false, coop = false;
	char error[200] = "";
} gGoto;

// Leaves a running level like QuittingGameModeState, which is local to the game's file.
struct LeaveLevel : public ModeState {
	LeaveLevel() : ModeState(nullptr) { }
	virtual ModeState* update(u32& result) { result = UPDATE_NONE; return this; }
	virtual void postUpdate()
	{
		if (gsys->mSoftResetPending) return;
		if (GameCoreSection* core = window<GameCoreSection>(windows().core)) core->exitStage();
		gameflow.mPauseAll                     = FALSE;
		gameflow.mNextOnePlayerSectionID       = ONEPLAYER_CardSelect;
		gameflow.mNextOnePlayerSectionOnDayEnd = ONEPLAYER_MapSelect;
		Jac_SceneExit(SCENE_Exit, 0);
		gsys->softReset();
	}
};

void goto_fail(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vsnprintf(gGoto.error, sizeof(gGoto.error), format, args);
	va_end(args);
	gGoto.phase = GOTO_Idle;
	printf("[playtest] goto failed: %s\n", gGoto.error);
}

void goto_redirect();
void goto_leave()
{
	if (gameflow.mCurrGameSectionID != SECTION_OnePlayer) {
		if (gameflow.mCurrGameSectionID != SECTION_Titles) return; // the title loads the sound banks first
		pc_coop_set_pending(false);
		gameflow.mIsChallengeMode        = FALSE;
		gameflow.mNextGameSectionID      = SECTION_OnePlayer;
		gameflow.mNextOnePlayerSectionID = ONEPLAYER_GameSetup;
		Jac_SceneExit(SCENE_Exit, 0);
		gsys->softReset();
	} else if (BaseGameSection* setup = game_setup()) {
		static LeaveLevel leave;
		leave.mParentSection  = setup;
		setup->mNextModeState = &leave;
	} else {
		// The next idle builds the new section at once, so no later frame could redirect it.
		Jac_SceneExit(SCENE_Exit, 0);
		gsys->softReset();
		return goto_redirect();
	}
	gGoto.phase = GOTO_Redirect;
}

// CardSelectSection's constructor and the exit of CardSelectSetupSection, without the screen.
void goto_redirect()
{
	flowCont.mCurrentStage = nullptr;
	playerState->initGame();
	generatorCache->initGame();
	pikiInfMgr.initGame();
	StageInfo* wanted = nullptr;
	FOREACH_NODE(StageInfo, flowCont.mStageList.mChild, stage)
	{
		stage->mHasInitialised = FALSE;
		stage->mStageInf.initGame();
		if (!wanted && stage->mStageID == gGoto.stage && stage->mChalStageID == CHALSTAGE_NOT) wanted = stage;
	}
	pc_window_input_reset_assignment();
	pc_coop_set_pending(gGoto.coop); // the first pad plays Olimar, the second one Louie
	pc_coop_set_captain(0, PC_CAPTAIN_OLIMAR);
	pc_coop_set_captain(1, PC_CAPTAIN_LOUIE);
	gameflow.mIsChallengeMode             = FALSE;
	gameflow.mGamePrefs.mMemCardSaveIndex = 0;
	gameflow.mGamePrefs.mHasSaveGame      = false;
	gameflow.mWorldClock.mCurrentDay      = 1;
	if (gGoto.slot >= 0) {
		MemoryCard& card = gameflow.mMemoryCard;
		card.getMemoryCardState(false);
		if (card.getMemoryCardState(true) != 0 || card.mSaveFileIndex < 0) return goto_fail("the memory card has no usable save file");
		CardQuickInfo infos[4];
		card.getQuickInfos(infos);
		const CardQuickInfo& info = infos[gGoto.slot];
		if (info.mSaveStatus != PlayState::ReadyToSave) return goto_fail("file %d is empty", gGoto.slot + 1);
		gameflow.mGamePrefs.mHasSaveGame        = true;
		gameflow.mSaveGameCrc                   = info.mCrc;
		gameflow.mGamePrefs.mMostRecentFileSlot = gGoto.slot;
		gameflow.mGamePrefs.mMemCardSaveIndex   = info.mMemCardSaveIndex + 1;
		gameflow.mWorldClock.mCurrentDay        = info.mCurrentDay;
		card.loadCurrentGame();
	} else {
		gameflow.mPlayState.Initialise();
		gameflow.mPlayState.mSaveStatus = PlayState::ReadyToSave;
		if (!gGoto.tutorials) {
			// As in a story some days old: every place is open, every tutorial has been seen, and the
			// chosen Onions stand there with some Pikmin (empty ones would throw out a seed).
			for (int stage = STAGE_START; stage < STAGE_COUNT; stage++) gameflow.mPlayState.openStage(stage);
			for (int flag = 0; flag < DEMOFLAG_COUNT; flag++) playerState->mDemoFlags.setFlagOnly(flag);
			playerState->mIsTutorialMode = false;
			for (int colour = PikiMinColor; colour < PikiColorCount; colour++) {
				if (!(gGoto.onions >> colour & 1)) continue;
				playerState->setContainer(colour);
				playerState->setBootContainer(colour);
				playerState->mDisplayPikiFlag |= 1 << colour;
				for (int i = 0; i < gGoto.stock; i++) pikiInfMgr.incPiki(colour, Leaf);
			}
		}
	}
	if (gGoto.day > 0) gameflow.mWorldClock.mCurrentDay = gGoto.day;
	gameflow.mCurrentStageID       = -1;
	gameflow.mPendingStageUnlockID = -1;
	if (gGoto.stage >= 0) {
		if (!wanted) return goto_fail("stages.ini has no story stage %s", kStages[gGoto.stage]);
		flowCont.mCurrentStage = wanted;
		snprintf(flowCont.mCurrStageFilePath, sizeof(flowCont.mCurrStageFilePath), "%s", wanted->mFileName);
		snprintf(flowCont.mDoorStageFilePath, sizeof(flowCont.mDoorStageFilePath), "%s", wanted->mFileName);
		gameflow.mWorldClock.setTime(gameflow.mParameters->mStartHour());
	}
	gameflow.mNextOnePlayerSectionID = gGoto.section;
	gGoto.phase                      = GOTO_Arrive;
}

void run_goto()
{
	if (gGoto.phase == GOTO_Idle || gsys->mIsLoadingActive) return;
	const bool changing = gsys->mSoftResetPending;
	switch (gGoto.phase) {
	case GOTO_Leave: if (!changing) goto_leave(); break;
	case GOTO_Redirect:
		if (changing && gameflow.mNextGameSectionID == SECTION_OnePlayer && gameflow.mNextOnePlayerSectionID == ONEPLAYER_CardSelect) goto_redirect();
		break;
	case GOTO_Arrive: if (!changing) gGoto.phase = GOTO_Idle; break;
	default: break;
	}
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

struct Reply {
	char* text;
	size_t cap;
	int operator()(int code, const char* format, ...) __attribute__((format(printf, 3, 4)))
	{
		va_list args;
		va_start(args, format);
		vsnprintf(text, cap, format, args);
		va_end(args);
		return code;
	}
};

// "day=3 stage=forest": returns the value of a key, or null.
const char* option(int argc, char** argv, const char* key)
{
	const size_t n = strlen(key);
	for (int i = 1; i < argc; i++) if (strncmp(argv[i], key, n) == 0 && argv[i][n] == '=') return argv[i] + n + 1;
	return nullptr;
}

// "captain=2" picks the second captain of a co-op game.
Navi* wanted_captain(int argc, char** argv)
{
	const char* number = option(argc, argv, "captain");
	return captain(number && atoi(number) == 2 ? 1 : 0);
}

int need_field(Reply& reply)
{
	if (loading() || !captain() || !mapMgr || !pikiMgr || gameflow.mNextOnePlayerSectionID != ONEPLAYER_NewPikiGame) return reply(PT_RETRY, "no captain on a field yet");
	return PT_OK;
}

void place_on_ground(Creature* creature, float x, float z)
{
	Vector3f at(x, mapMgr->getMinY(x, z, true), z);
	creature->resetPosition(at);
	creature->mSRT.t = at;
	creature->mVelocity.set(0.0f, 0.0f, 0.0f);
	creature->mTargetVelocity.set(0.0f, 0.0f, 0.0f);
}

int cmd_teleport(int argc, char** argv, Reply& reply)
{
	if (argc < 3) return reply(PT_ERROR, "teleport <x> <z>");
	if (const int wait = need_field(reply)) return wait;
	Navi* navi    = wanted_captain(argc, argv);
	if (!navi) return reply(PT_ERROR, "there is no such captain");
	const float x = (float)atof(argv[1]), z = (float)atof(argv[2]);
	int moved = 0;
	Iterator it(pikiMgr);
	CI_LOOP(it)
	{
		Piki* piki = static_cast<Piki*>(*it);
		if (!piki->isAlive() || piki->mMode != PikiMode::FormationMode || piki->mNavi != navi) continue;
		const float angle = moved * 0.7f, radius = 15.0f + moved * 0.6f;
		place_on_ground(piki, x + cosf(angle) * radius, z + sinf(angle) * radius);
		moved++;
	}
	place_on_ground(navi, x, z);
	return reply(PT_OK, "captain at %.0f, %.0f, %.0f with %d Pikmin", navi->mSRT.t.x, navi->mSRT.t.y, navi->mSRT.t.z, moved);
}

int cmd_squad(int argc, char** argv, Reply& reply)
{
	if (argc < 3) return reply(PT_ERROR, "squad <red|yellow|blue> <count> [leaf|bud|flower]");
	const int colour = find_name(kColours, 3, argv[1]);
	const int happa  = argc > 3 && !strchr(argv[3], '=') ? find_name(kHappa, 3, argv[3]) : Leaf;
	const int wanted = atoi(argv[2]);
	if (colour < 0) return reply(PT_ERROR, "unknown colour %s", argv[1]);
	if (happa < 0) return reply(PT_ERROR, "unknown maturity %s", argv[3]);
	if (const int wait = need_field(reply)) return wait;
	Navi* navi = wanted_captain(argc, argv);
	if (!navi) return reply(PT_ERROR, "there is no such captain");
	int have = 0;
	Iterator it(pikiMgr);
	CI_LOOP(it)
	{
		Piki* piki = static_cast<Piki*>(*it);
		if (!piki->isAlive() || piki->mMode != PikiMode::FormationMode || piki->mNavi != navi || piki->mColor != colour) continue;
		if (have < wanted) {
			piki->setFlower(happa);
			have++;
		} else {
			piki->changeMode(PikiMode::FreeMode, navi); // too many: they stay on the field, idle
		}
	}
	while (have < wanted) {
		Piki* piki = static_cast<Piki*>(pikiMgr->birth());
		if (!piki) return reply(PT_ERROR, "the field is full after %d of %d", have, wanted);
		piki->init(navi);
		const float angle = have * 0.7f, radius = 20.0f + have * 0.6f;
		piki->initColor(colour);
		piki->setFlower(happa);
		place_on_ground(piki, navi->mSRT.t.x + cosf(angle) * radius, navi->mSRT.t.z + sinf(angle) * radius);
		piki->changeMode(PikiMode::FormationMode, navi);
		have++;
	}
	return reply(PT_OK, "%d %s %s in the squad", have, kColours[colour], kHappa[happa]);
}

int cmd_sun(int argc, char** argv, Reply& reply)
{
	if (argc < 2) return reply(PT_ERROR, "sun <0..1>");
	if (const int wait = need_field(reply)) return wait;
	const float start = gameflow.mParameters->mStartHour(), end = gameflow.mParameters->mEndHour();
	const float part  = (float)atof(argv[1]);
	if (part < 0.0f || part > 1.0f) return reply(PT_ERROR, "sun is 0 to 1");
	gameflow.mWorldClock.setTime(start + (end - start) * part);
	return reply(PT_OK, "%.2f o'clock", gameflow.mWorldClock.mTimeOfDay);
}

int cmd_goto(int argc, char** argv, Reply& reply)
{
	Goto wanted;
	if (const char* stage = option(argc, argv, "stage")) {
		wanted.stage = find_name(kStages, 5, stage);
		if (strcmp(stage, "impact") == 0) wanted.stage = STAGE_Practice;
		if (strcmp(stage, "hope") == 0 || strcmp(stage, "forest_of_hope") == 0) wanted.stage = STAGE_Forest;
		if (strcmp(stage, "navel") == 0 || strcmp(stage, "forest_navel") == 0) wanted.stage = STAGE_Cave;
		if (strcmp(stage, "spring") == 0 || strcmp(stage, "distant_spring") == 0) wanted.stage = STAGE_Yakushima;
		if (strcmp(stage, "final_trial") == 0) wanted.stage = STAGE_Last;
		if (wanted.stage < 0) return reply(PT_ERROR, "unknown stage %s (practice, forest, cave, yakushima, last)", stage);
	}
	if (const char* day = option(argc, argv, "day")) wanted.day = atoi(day);
	if (const char* slot = option(argc, argv, "slot")) wanted.slot = atoi(slot) - 1;
	if (const char* stock = option(argc, argv, "stock")) wanted.stock = atoi(stock);
	if (const char* coop = option(argc, argv, "coop")) wanted.coop = strcmp(coop, "on") == 0;
	if (const char* tutorials = option(argc, argv, "tutorials")) wanted.tutorials = strcmp(tutorials, "on") == 0;
	if (const char* onions = option(argc, argv, "onions")) {
		wanted.onions = strcmp(onions, "all") == 0 ? 7 : 0;
		for (int colour = 0; colour < 3; colour++) if (strstr(onions, kColours[colour])) wanted.onions |= 1 << colour;
	}
	const char* scene = option(argc, argv, "scene");
	if (scene && strcmp(scene, "map_select") == 0) wanted.section = ONEPLAYER_MapSelect;
	else if (scene && strcmp(scene, "gameplay") != 0) return reply(PT_ERROR, "unknown scene %s (gameplay, map_select)", scene);
	if (wanted.section == ONEPLAYER_NewPikiGame && wanted.stage < 0) return reply(PT_ERROR, "goto stage=<name> [day=<1-30>] [slot=<1-3>] [onions=all|red,blue] [tutorials=on], or goto scene=map_select");
	if (wanted.day < 0 || wanted.day > MAX_DAYS || wanted.slot < -1 || wanted.slot > 2) return reply(PT_ERROR, "day is 1 to %d, slot is 1 to 3", MAX_DAYS);
	if (wanted.stock < 0 || wanted.stock > 900) return reply(PT_ERROR, "stock is 0 to 900 Pikmin in each Onion");
	if (gGoto.phase != GOTO_Idle) return reply(PT_RETRY, "another goto is running");
	if (pc_captain_prompt_active() || pc_newgame_prompt_active() || pc_playercount_prompt_active() || pc_devassign_prompt_active()) {
		return reply(PT_ERROR, "answer the open prompt first, it would stay behind");
	}
	wanted.phase = GOTO_Leave;
	gGoto        = wanted;
	return reply(PT_OK, "on the way");
}

int cmd_kill_nearest(int, char**, Reply& reply)
{
	if (const int wait = need_field(reply)) return wait;
	if (!tekiMgr) return reply(PT_ERROR, "no enemies on this stage");
	Navi* navi    = captain();
	Teki* nearest = nullptr;
	float best    = 0.0f;
	Iterator it(tekiMgr);
	CI_LOOP(it)
	{
		Teki* teki = static_cast<Teki*>(*it);
		if (!teki->isAlive()) continue;
		const float dx = teki->mSRT.t.x - navi->mSRT.t.x, dz = teki->mSRT.t.z - navi->mSRT.t.z, d = dx * dx + dz * dz;
		if (!nearest || d < best) { nearest = teki; best = d; }
	}
	if (!nearest) return reply(PT_ERROR, "no living enemy");
	nearest->mHealth = 0.0f;
	return reply(PT_OK, "enemy type %d at %.0f, %.0f", (int)nearest->mTekiType, nearest->mSRT.t.x, nearest->mSRT.t.z);
}

int cmd_end_day(int, char**, Reply& reply)
{
	if (const int wait = need_field(reply)) return wait;
	GameCoreSection* core = window<GameCoreSection>(windows().core);
	if (!core || !mode_is(game_setup(), "RunningModeState")) return reply(PT_RETRY, "the level is not running yet");
	core->forceDayEnd(); // what "Go to Sunset" does
	gameflow.mIsPauseAllowed    = FALSE;
	gameflow.mIsDayEndTriggered = TRUE;
	return reply(PT_OK, "the day ends");
}

// The files of the memory card, as the file select reads them.
int cmd_files(int, char**, Reply& reply)
{
	if (loading() || gameflow.mCurrGameSectionID == SECTION_NinLogo) return reply(PT_RETRY, "the card is not ready yet");
	MemoryCard& card = gameflow.mMemoryCard;
	card.getMemoryCardState(false);
	if (card.getMemoryCardState(true) != 0 || card.mSaveFileIndex < 0) return reply(PT_ERROR, "the memory card has no usable save file");
	CardQuickInfo infos[4];
	card.getQuickInfos(infos);
	size_t n = 0;
	for (int slot = 0; slot < 3; slot++) {
		const CardQuickInfo& info = infos[slot];
		if (info.mSaveStatus != PlayState::ReadyToSave) n += (size_t)snprintf(reply.text + n, reply.cap - n, "file %d: empty\n", slot + 1);
		else n += (size_t)snprintf(reply.text + n, reply.cap - n, "file %d: day %d, %d parts, red %d, yellow %d, blue %d\n", slot + 1, info.mCurrentDay,
		                           info.mCurrentPartsCount, info.mRedPikiCount, info.mYellowPikiCount, info.mBluePikiCount);
	}
	return PT_OK;
}

int cmd_text(int, char**, Reply& reply)
{
	static TextWindow text;
	if (loading() || !game_setup() || !gameflow.mIsTutorialTextActive || !read_text(text)) return reply(PT_ERROR, "no text window is open");
	return reply(PT_OK, "page %d: %s", text.page, text.text);
}

int cmd_health(int argc, char** argv, Reply& reply)
{
	if (argc < 2) return reply(PT_ERROR, "health <points>");
	if (const int wait = need_field(reply)) return wait;
	captain()->mHealth = (float)atof(argv[1]);
	return reply(PT_OK, "captain health %.0f of %.0f", captain()->mHealth, captain()->mMaxHealth);
}

struct Command { const char *name, *usage; int (*run)(int, char**, Reply&); };
int cmd_help(int, char**, Reply& reply);
const Command kCommands[] = {
	{ "help", "help", cmd_help },
	{ "goto", "goto stage=<practice|forest|cave|yakushima|last> [day=<1-30>] [slot=<1-3>] [onions=all|none|red,blue] [stock=<n>] [tutorials=on] [coop=on] | goto scene=map_select [slot=<1-3>]", cmd_goto },
	{ "squad", "squad <red|yellow|blue> <count> [leaf|bud|flower] [captain=2]", cmd_squad },
	{ "teleport", "teleport <x> <z> [captain=2]", cmd_teleport },
	{ "sun", "sun <0..1>", cmd_sun },
	{ "end_day", "end_day", cmd_end_day },
	{ "kill_nearest", "kill_nearest", cmd_kill_nearest },
	{ "health", "health <points>", cmd_health },
	{ "files", "files", cmd_files },
	{ "text", "text", cmd_text },
};
int cmd_help(int, char**, Reply& reply)
{
	size_t n = 0;
	for (const Command& command : kCommands) n += (size_t)snprintf(reply.text + n, n < reply.cap ? reply.cap - n : 0, "%s\n", command.usage);
	return PT_OK;
}

} // namespace

int pt_telemetry(char* text, size_t cap)
{
	if (!gsys) return 0;
	run_goto();
	Json json(text, cap);
	const bool busy        = loading();
	BaseGameSection* setup = busy ? nullptr : game_setup();
	const Place at         = place(setup);
	json.integer("tick", (long)gsys->mTotalFrames);
	json.string("scene", at.scene);
	char raw[160];
	const char* mode = mode_name(setup);
	snprintf(raw, sizeof(raw), "%d/%d%s%s", gameflow.mCurrGameSectionID, (int)gameflow.mNextOnePlayerSectionID, mode ? "/" : "", mode ? mode : "");
	json.string("scene_raw", raw);
	json.boolean("loading", busy || gGoto.phase != GOTO_Idle || gsys->getFade() < 1.0f);
	json.string("ui", busy ? nullptr : at.ui);
	if (at.ui && at.selection >= 0) json.integer("ui_sel", at.selection); else json.null("ui_sel");
	if (gGoto.error[0]) json.string("goto_error", gGoto.error);

	const bool story = !busy && gameflow.mCurrGameSectionID == SECTION_OnePlayer && gameflow.mNextOnePlayerSectionID != ONEPLAYER_GameSetup;
	if (story) json.integer("day", gameflow.mWorldClock.mCurrentDay); else json.null("day");
	if (setup && flowCont.mCurrentStage && flowCont.mCurrentStage->mStageID < STAGE_COUNT) json.string("stage", kStages[flowCont.mCurrentStage->mStageID]);
	else json.null("stage");
	if (setup) json.number("sun", sun()); else json.null("sun");
	char movie[32];
	json.string("movie", busy ? nullptr : movie_name(movie, sizeof(movie)));
	json.boolean("paused", setup && (gameflow.mPauseAll || (at.ui && strncmp(at.ui, "pause", 5) == 0)));

	static TextWindow page;
	if (setup && gameflow.mIsTutorialTextActive && read_text(page)) {
		json.integer("ui_page", page.page);
		json.string("ui_text", page.text);
	} else {
		json.null("ui_text");
	}

	Navi* navi = setup ? captain() : nullptr;
	if (navi && navi->getCurrState()) {
		const int state = navi->getCurrState()->getID();
		const bool free = state == NAVISTATE_Walk && !gameflow.mPauseAll && !gameflow.mIsUIOverlayActive && !gameflow.mMoviePlayer->mIsActive;
		json.boolean("control", free);
		captain_json(json, navi, "captain", "cam");
		Navi* second = captain(1);
		if (second && second->getCurrState()) {
			captain_json(json, second, "captain2", "cam2");
			json.integer("squad2", count_pikmin(second).squad);
		}
		json.boolean("coop", pc_coop_active());
		json.key("cursor");
		json.raw("[%.1f,%.1f,%.1f]", navi->mCursorWorldPos.x, navi->mCursorWorldPos.y, navi->mCursorWorldPos.z);
		const Count count = count_pikmin(navi);
		json.open("pikmin");
		json.integer("squad", count.squad);
		json.integer("field", count.field);
		for (int colour = 0; colour < PikiColorCount; colour++) json.integer(kColours[colour], count.colour[colour]);
		for (int happa = 0; happa < PikiHappaCount; happa++) json.integer(kHappa[happa], count.happa[happa]);
		json.integer("onions", GameStat::containerPikis);
		json.integer("sprouts", GameStat::mePikis);
		json.integer("dead", GameStat::deadPikis);
		json.close();
		json.integer("parts", playerState ? playerState->getCurrParts() : 0);
	} else {
		json.boolean("control", false);
		json.null("captain");
		json.null("cam");
		json.null("cursor");
		json.null("pikmin");
	}
	json.close();
	return (int)json.n;
}

int pt_command(const char* line, char* text, size_t cap)
{
	Reply reply = { text, cap };
	char words[1024];
	char* argv[16];
	int argc = 0;
	snprintf(words, sizeof(words), "%s", line);
	for (char* word = strtok(words, " \t"); word && argc < 16; word = strtok(nullptr, " \t")) argv[argc++] = word;
	if (argc == 0) return reply(PT_ERROR, "empty command");
	for (const Command& command : kCommands) if (strcmp(command.name, argv[0]) == 0) return command.run(argc, argv, reply);
	return reply(PT_ERROR, "unknown command %s, see help", argv[0]);
}
