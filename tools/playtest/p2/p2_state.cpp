// Reads where the game is: section, state, open screen, captain, Pikmin, day.
#include "p2_common.h"
#include "pc_p2_rules.h"

#include <typeinfo>

#include "BootSection.h"
#include "Camera.h"
#include "Controller.h"
#include "Game/CameraMgr.h"
#include "Game/Cave/Info.h"
#include "Game/Data.h"
#include "Game/GameSystem.h"
#include "Game/MapMgr.h"
#include "Game/MoviePlayer.h"
#include "Game/Navi.h"
#include "Game/NaviState.h"
#include "Game/PikiMgr.h"
#include "Game/SingleGame.h"
#include "Game/SingleGameSection.h"
#include "Game/TimeMgr.h"
#include "Game/VsGame.h"
#include "Game/VsGameSection.h"
#include "Game/gamePlayData.h"
#include "Game/gameStat.h"
#include "Game/mapParts.h"
#include "GameFlow.h"
#include "Screen/Enums.h"
#include "Screen/Game2DMgr.h"
#include "System.h"
#include "Title.h"
#include "ebi/FileSelect.h"
#include "kh/khWorldMap.h"
#include "wipe.h"

#include "pc_p2_coop.h"
#include "settings/pc_settings.h"

extern "C" u32 gPcSectionTicks;

using namespace Game;

// ------------------------------------------------------------ where the game is

static const struct {
	const char* mType;
	SectionKind mKind;
} kSections[] = {
	{ "11BootSection", SEC_Boot },
	{ "N5Title7SectionE", SEC_Title },
	{ "N4Demo7SectionE", SEC_Demo },
	{ "N4Game17SingleGameSectionE", SEC_Single },
	{ "N4Game13VsGameSectionE", SEC_Vs },
};

Where where()
{
	Where at;
	memset(&at, 0, sizeof(at));
	at.mState = -1;
	if (!sys || !sys->mGameFlow || !sys->mGameFlow->mSection) return at;
	// The root menu section returns its child, or null between two sections.
	at.mSection = static_cast<Section*>(sys->mGameFlow->getCurrentSection());
	if (!at.mSection) return at;

	// The class name read through the object's own vtable. dynamic_cast would
	// compare type_info addresses across two images.
	at.mTypeName = typeid(*at.mSection).name();
	at.mKind     = SEC_Other;
	for (const auto& entry : kSections)
		if (strcmp(entry.mType, at.mTypeName) == 0) at.mKind = entry.mKind;

	switch (at.mKind) {
	case SEC_Boot:
		at.mState = static_cast<BootSection*>(at.mSection)->mStateID;
		break;
	case SEC_Title:
		at.mTitle = static_cast<Title::Section*>(at.mSection);
		at.mState = at.mTitle->mState;
		break;
	case SEC_Single: {
		SingleGameSection* single = static_cast<SingleGameSection*>(at.mSection);
		at.mSingle                = single;
		// gameSystem is null until init() ran and after the section died.
		if (!gameSystem || !single->mFsm || !single->mCurrentState) break;
		at.mState = single->mCurrentState->mId;
		if (!single->mTheExpHeap || !naviMgr || naviMgr->mMax < 2 || !mapMgr || !pikiMgr) break;
		if (at.mState == SingleGame::SGS_Game)
			at.mWorld = !static_cast<SingleGame::GameState*>(single->mCurrentState)->mInSaveScreen;
		else if (at.mState == SingleGame::SGS_Cave)
			at.mWorld = !static_cast<SingleGame::CaveState*>(single->mCurrentState)->mDrawSave;
		else
			at.mWorld = at.mState == SingleGame::SGS_DayEnd;
		break;
	}
	case SEC_Vs: {
		VsGameSection* vs = static_cast<VsGameSection*>(at.mSection);
		at.mVs            = vs;
		if (!gameSystem || !vs->mFsm || !vs->mCurrentState) break;
		at.mState = vs->mCurrentState->mId;
		if (!vs->mTheExpHeap || !naviMgr || naviMgr->mMax < 2 || !mapMgr || !pikiMgr) break;
		at.mWorld = at.mState == VsGame::VGS_Game || at.mState == VsGame::VGS_VS;
		break;
	}
	default:
		break;
	}
	return at;
}

bool isMoviePlaying(const char** nameOut)
{
	if (nameOut) *nameOut = nullptr;
	if (!moviePlayer || moviePlayer->mDemoState == DEMOSTATE_Inactive) return false;
	if (nameOut) *nameOut = moviePlayer->mCurrentConfig ? moviePlayer->mCurrentConfig->mMovieNameBuffer2 : "ending";
	return true;
}

static SceneType sceneType()
{
	if (!Screen::gGame2DMgr || !Screen::gGame2DMgr->mScreenMgr || !Screen::gGame2DMgr->mScreenMgr->mBackupScene) return SCENE_DUMMY;
	return Screen::gGame2DMgr->mScreenMgr->getSceneType();
}

bool screenBusy()
{
	return Screen::gGame2DMgr && Screen::gGame2DMgr->mScreenMgr && Screen::gGame2DMgr->mScreenMgr->isCurrentSceneLoading();
}

// HUD scenes and loading titles are not menus.
static const NamedId kScenes[] = {
	{ SCENE_CONTENA_BLUE, "onion_blue", nullptr },
	{ SCENE_CONTENA_RED, "onion_red", nullptr },
	{ SCENE_CONTENA_YELLOW, "onion_yellow", nullptr },
	{ SCENE_CONTENA_WHITE, "ship_white", nullptr },
	{ SCENE_CONTENA_PURPLE, "ship_purple", nullptr },
	{ SCENE_UFO_MENU, "ship_menu", nullptr },
	{ SCENE_PAUSE_MENU, "pause", nullptr },
	{ SCENE_PAUSE_MENU_DOUKUTU, "pause_cave", nullptr },
	{ SCENE_PAUSE_MENU_ITEMS, "pause_items", nullptr },
	{ SCENE_PAUSE_MENU_MAP, "pause_map", nullptr },
	{ SCENE_PAUSE_MENU_VS, "pause_vs", nullptr },
	{ SCENE_PAUSE_MENU_CONTROLS, "pause_controls", nullptr },
	{ SCENE_CAVE_IN_MENU, "cave_enter_prompt", nullptr },
	{ SCENE_KANKETU_MENU, "geyser_prompt", nullptr },
	{ SCENE_CAVE_MORE_MENU, "next_floor_prompt", nullptr },
	{ SCENE_KANTEI_DEMO, "treasure_salvage", nullptr },
	{ SCENE_SPECIAL_ITEM, "special_item", nullptr },
	{ SCENE_SAVE, "save", nullptr },
	{ SCENE_FINAL_MSG, "final_message", nullptr },
	{ SCENE_WORLD_MAP_INFO_WINDOW_0, "map_info_land", nullptr },
	{ SCENE_WORLD_MAP_INFO_WINDOW_1, "map_info_title", nullptr },
	{ SCENE_GAME_OVER_GENERAL, "game_over", nullptr },
	{ SCENE_ORIMA_DOWN, "olimar_down", nullptr },
	{ SCENE_LUJI_DOWN, "louie_down", nullptr },
	{ SCENE_PRESIDENT_DOWN, "president_down", nullptr },
	{ SCENE_PIKMIN_DOWN, "pikmin_extinction", nullptr },
	{ SCENE_ZUKAN_ENEMY, "piklopedia", nullptr },
	{ SCENE_ZUKAN_ITEM, "treasure_hoard", nullptr },
	{ SCENE_HIGH_SCORE, "high_score", nullptr },
	{ SCENE_CHALLENGE_SELECT, "challenge_select", nullptr },
	{ SCENE_CHALLENGE_RESULT, "challenge_result", nullptr },
	{ SCENE_VS_SELECT, "vs_select", nullptr },
	{ SCENE_CAVE_RESULT, "cave_result", nullptr },
	{ SCENE_FINAL_FLOOR, "final_floor", nullptr },
	{ SCENE_DAY_END_RESULT_ITEM, "day_result_treasure", nullptr },
	{ SCENE_DAY_END_RESULT_INC_P, "day_result_pikmin", nullptr },
	{ SCENE_DAY_END_RESULT_MAIL, "day_result_mail", nullptr },
	{ SCENE_DAY_END_RESULT_TITL, "day_result_title", nullptr },
	{ SCENE_FINAL_RESULT, "final_result", nullptr },
	{ SCENE_PAY_DEPT, "debt_message", nullptr },
	{ SCENE_WIN_LOSE, "win_lose", nullptr },
	{ SCENE_WIN_LOSE_REASON, "win_lose_reason", nullptr },
};

static const char* titleUi(Title::Section* title)
{
	switch (title->mState) {
	case Title::Section::State_Options: return "options";
	case Title::Section::State_Bonus: return "bonus";
	case Title::Section::State_HiScore: return "high_score";
	default: break;
	}
	switch (title->mMainTitleMgr.mState) {
	case ebi::TMainTitleMgr::PressStart: return "press_start";
	case ebi::TMainTitleMgr::MainMenu: return "title_menu";
	default: return nullptr;
	}
}

const char* uiName(const Where& at)
{
	// Windows that the port draws itself, on top of everything.
	if (pc_erased_notice_active()) return "erased_notice";
	if (pc_captain_select_active()) return "captains";
	if (pc_newgame_prompt_active()) return "new_game";
	if (pc_devassign_prompt_active()) return "controller_assign";
	if (pc_speedrun_menu_active()) return "speedrun_menu";
	if (at.mTitle) return titleUi(at.mTitle);
	if (at.mState < 0) return nullptr;
	if (at.mSingle && at.mState == SingleGame::SGS_File) {
		SingleGame::FileState* file = static_cast<SingleGame::FileState*>(at.mSingle->mCurrentState);
		if (!file->mMainHeap || file->mIsNotInitialized || !file->mFSMgr) return nullptr;
		if (file->mFSMgr->getStateID() == ebi::FileSelect::FSSTATE_CardError) return "card_error";
		return file->mFSMgr->getStateID() == ebi::FileSelect::FSState_ScreenFileSelect ? "file_select" : nullptr;
	}
	const SceneType type = sceneType();
	for (const auto& scene : kScenes)
		if (scene.mId == type) return scene.mName;
	return nullptr;
}

// The chosen row, so that a press in a menu can be seen to land.
static void selectionJson(Json& json, const Where& at, const char* ui)
{
	if (at.mTitle && at.mState == Title::Section::State_MainTitle && ui && strcmp(ui, "title_menu") == 0) {
		json.integer("ui_sel", at.mTitle->mMainTitleMgr.mTitleMenu.mSelectID);
	} else if (at.mSingle && at.mState == SingleGame::SGS_File && ui && strcmp(ui, "file_select") == 0) {
		ebi::FS::TMgr& files = static_cast<SingleGame::FileState*>(at.mSingle->mCurrentState)->mFSMgr->mMgrFS;
		char text[48];
		snprintf(text, sizeof(text), "file %d, step %d", (int)files.mCurrSelection + 1, files.getStateID());
		json.str("ui_sel", text);
	} else if (at.mSingle && at.mState == SingleGame::SGS_Select && !isLoading(at)) {
		const int course = static_cast<SingleGame::SelectState*>(at.mSingle->mCurrentState)->mWorldMap->mCurrentCourseIndex;
		json.str("ui_sel", courseName(course));
	} else if (at.mSingle && at.mState == SingleGame::SGS_Zukan && !isLoading(at)) {
		const bool items = Screen::gGame2DMgr->isZukanItem();
		const int id     = items ? Screen::gGame2DMgr->getZukanItemCurrSelectId() : Screen::gGame2DMgr->getZukanEnemyCurrSelectId();
		if (items) json.integer("ui_sel", id);
		else json.str("ui_sel", id < 0 ? "none" : enemyName(id));
	} else {
		json.null("ui_sel");
	}
}

static bool startsWith(const char* text, const char* prefix) { return text && strncmp(text, prefix, strlen(prefix)) == 0; }

const char* sceneName(const Where& at)
{
	const char* ui = uiName(at);
	if (ui && strcmp(ui, "captains") == 0) return "captains_screen";
	switch (at.mKind) {
	case SEC_None: return sys && sys->mGameFlow && sys->mGameFlow->mSection ? "loading" : "boot";
	case SEC_Boot: return "boot";
	case SEC_Demo: return "attract";
	case SEC_Other: return "other";
	case SEC_Title:
		if (at.mState == Title::Section::State_Options) return "options";
		if (at.mState == Title::Section::State_Bonus) return "bonus";
		if (at.mState == Title::Section::State_HiScore) return "high_score";
		return "title";
	default: break;
	}
	if (at.mState < 0) return "loading";

	const bool movie = isMoviePlaying(nullptr);
	const bool pause = startsWith(ui, "pause");
	const bool onion = startsWith(ui, "onion") || startsWith(ui, "ship");
	if (at.mSingle) {
		switch (at.mState) {
		case SingleGame::SGS_File: return "file_select";
		case SingleGame::SGS_Select: return "map_select";
		case SingleGame::SGS_Load: return "loading";
		case SingleGame::SGS_Zukan: return "piklopedia";
		case SingleGame::SGS_Movie: return "movie";
		case SingleGame::SGS_Ending: return "ending";
		case SingleGame::SGS_MainResult:
		case SingleGame::SGS_CaveResult: return "results";
		case SingleGame::SGS_DayEnd:
		case SingleGame::SGS_CaveDayEnd: return movie ? "movie" : "day_end";
		case SingleGame::SGS_Game:
		case SingleGame::SGS_Cave:
			if (movie) return "movie";
			if (pause) return "pause";
			if (onion) return "onion_menu";
			if (ui && strcmp(ui, "save") == 0) return "save";
			return at.mState == SingleGame::SGS_Game ? "gameplay" : "cave";
		}
		return "other";
	}
	const bool versus = gameSystem->isVersusMode();
	switch (at.mState) {
	case VsGame::VGS_Title: return versus ? "vs_select" : "challenge_select";
	case VsGame::VGS_Load: return "loading";
	case VsGame::VGS_Result: return "results";
	case VsGame::VGS_Game:
	case VsGame::VGS_VS:
		if (movie) return "movie";
		if (pause) return "pause";
		return versus ? "battle" : "challenge";
	}
	return "other";
}

bool isLoading(const Where& at)
{
	switch (at.mKind) {
	case SEC_None:
	case SEC_Boot: return true;
	case SEC_Title: return at.mState == Title::Section::State_Init || !at.mSection->mIsMainActive;
	case SEC_Single:
	case SEC_Vs: break;
	default: return false;
	}
	if (at.mState < 0 || !at.mSection->mIsMainActive) return true;
	BaseGameSection* section = static_cast<BaseGameSection*>(at.mSection);
	if (section->mDisplayWiper && section->mDisplayWiper->isBlack()) return true;
	if (moviePlayer && moviePlayer->mDemoState >= DEMOSTATE_Fadeout && moviePlayer->mDemoState <= DEMOSTATE_Starting) return true;
	if (moviePlayer && moviePlayer->mDemoState == DEMOSTATE_Finishing) return true;
	if (at.mSingle) {
		switch (at.mState) {
		case SingleGame::SGS_Load: return true;
		case SingleGame::SGS_File: {
			SingleGame::FileState* file = static_cast<SingleGame::FileState*>(at.mSingle->mCurrentState);
			return !file->mMainHeap || file->mIsNotInitialized;
		}
		case SingleGame::SGS_Select:
			return static_cast<SingleGame::SelectState*>(at.mSingle->mCurrentState)->mState != SingleGame::SelectState::SELECTSTATE_Draw;
		case SingleGame::SGS_Zukan: return !static_cast<SingleGame::ZukanState*>(at.mSingle->mCurrentState)->mDoDraw;
		case SingleGame::SGS_MainResult:
			return static_cast<SingleGame::MainResultState*>(at.mSingle->mCurrentState)->mStatus
			    == SingleGame::MainResultState::Result_LoadData;
		}
		return false;
	}
	if (at.mState == VsGame::VGS_Load) return true;
	if (at.mState == VsGame::VGS_Title)
		return static_cast<VsGame::TitleState*>(at.mVs->mCurrentState)->mTitleStage != VsGame::TitleState::VSTITLE_Display
		    && !pc_captain_select_active();
	return false;
}

Navi* activeNavi(const Where& at)
{
	if (!at.mWorld) return nullptr;
	if (Navi* navi = naviMgr->getActiveNavi()) return navi;
	// Nobody has a controller while the camera moves between captains.
	const int previous = gameSystem->mSection ? gameSystem->mSection->mPrevNaviIdx : 0;
	return naviMgr->getAt(previous == NAVIID_Louie ? NAVIID_Louie : NAVIID_Olimar);
}

static const NamedId kNaviStates[] = {
	{ NSID_Walk, "walk", nullptr },
	{ NSID_Follow, "follow", nullptr },
	{ NSID_Punch, "punch", nullptr },
	{ NSID_Change, "change", nullptr },
	{ NSID_Gather, "whistle", nullptr },
	{ NSID_Throw, "throw", nullptr },
	{ NSID_ThrowWait, "throw_wait", nullptr },
	{ NSID_Dope, "spray", nullptr },
	{ NSID_Nuku, "pluck", nullptr },
	{ NSID_NukuAdjust, "pluck_approach", nullptr },
	{ NSID_Container, "onion_menu", nullptr },
	{ NSID_Absorb, "drink", nullptr },
	{ NSID_Flick, "flicked", nullptr },
	{ NSID_Damaged, "damaged", nullptr },
	{ NSID_Pressed, "pressed", nullptr },
	{ NSID_FallMeck, "buried_by_enemy", nullptr },
	{ NSID_KokeDamage, "tripped", nullptr },
	{ NSID_Sarai, "carried_off", nullptr },
	{ NSID_SaraiExit, "carried_off_end", nullptr },
	{ NSID_Dead, "dead", nullptr },
	{ NSID_Stuck, "stuck", nullptr },
	{ NSID_Demo_Ufo, "demo_ship", nullptr },
	{ NSID_Demo_HoleIn, "demo_hole", nullptr },
	{ NSID_Pellet, "carried_as_pellet", nullptr },
	{ NSID_CarryBomb, "carry_bomb", nullptr },
	{ NSID_Climb, "climb", nullptr },
	{ NSID_PathMove, "path_move", nullptr },
};

int captainStateName(Navi* navi, const char** nameOut)
{
	const int id = navi->mCurrentState ? navi->mCurrentState->mId : -1;
	*nameOut     = nullptr;
	for (const auto& state : kNaviStates)
		if (state.mId == id) *nameOut = state.mName;
	return id;
}

bool hasControl(const Where& at)
{
	if (!at.mWorld || at.mState == SingleGame::SGS_DayEnd || isMoviePlaying(nullptr)) return false;
	if (!gameSystem->isFlag(GAMESYS_IsPlaying) || gameSystem->paused() || gameSystem->mIsFrozen || uiName(at)) return false;
	Navi* navi = naviMgr->getActiveNavi();
	if (!navi || !navi->isAlive() || !navi->mCurrentState) return false;
	const int state = navi->mCurrentState->mId;
	return state == NSID_Walk || state == NSID_Gather || state == NSID_ThrowWait || state == NSID_Throw;
}

int courseIndex(const Where& at)
{
	if (!at.mSingle || at.mState < 0 || !at.mSingle->mCurrentCourseInfo) return -1;
	switch (at.mState) {
	case SingleGame::SGS_File:
	case SingleGame::SGS_Select:
	case SingleGame::SGS_Movie: return -1;
	default: return (int)at.mSingle->mCurrentCourseInfo->mCourseIndex;
	}
}

// ------------------------------------------------------------------- telemetry

unsigned long gFrames = 0;
unsigned long frameCount() { return gFrames; }

static void captainJson(Json& json, const char* name, Navi* navi)
{
	if (!navi) {
		json.null(name);
		return;
	}
	const Vector3f pos = navi->getPosition();
	const char* state  = nullptr;
	const int stateId  = captainStateName(navi, &state);
	json.open(name, '{');
	json.num("x", pos.x);
	json.num("y", pos.y);
	json.num("z", pos.z);
	json.num("facing", navi->getFaceDir(), 3);
	json.num("hp", navi->mHealth);
	json.num("hp_ratio", navi->getLifeRatio(), 3);
	json.str("state", state);
	json.integer("state_id", stateId);
	json.str("who", navi->mNaviIndex == NAVIID_Olimar ? "olimar" : "louie");
	json.boolean("alive", navi->isAlive());
	json.boolean("water", navi->inWater());
	json.close('}');
}

static void vectorXZ(Json& json, const char* name, float x, float z)
{
	json.open(name, '[');
	json.num(nullptr, x, 3);
	json.num(nullptr, z, 3);
	json.close(']');
}

// Unit vectors of Navi::makeVelocity: stick up walks along front2D, stick
// right walks against side2D.
static void cameraJson(Json& json, Navi* navi)
{
	if (!navi || !navi->mCamera) {
		json.null("cam");
		return;
	}
	const Vector3f side = navi->mCamera->getSideVector();
	const Vector3f up   = navi->mCamera->getUpVector();
	const Vector3f view = navi->mCamera->getViewVector();
	const Vector3f front = up.y > view.y ? view : up;
	const float fl       = sqrtf(front.x * front.x + front.z * front.z);
	const float sl       = sqrtf(side.x * side.x + side.z * side.z);
	if (fl < 1e-4f || sl < 1e-4f) {
		json.null("cam");
		return;
	}
	json.open("cam", '{');
	vectorXZ(json, "fwd", front.x / fl, front.z / fl);
	vectorXZ(json, "right", -side.x / sl, -side.z / sl);
	json.close('}');
}

static void pikminJson(Json& json, const Where& at, Navi* navi)
{
	if (!at.mWorld || !navi) {
		json.null("pikmin");
		return;
	}
	json.open("pikmin", '{');
	json.integer("squad", GameStat::formationPikis.mCounter[navi->mNaviIndex]);
	json.integer("field", GameStat::getMapPikmins(AllPikminCalcs));
	json.integer("sprouts", GameStat::mePikis);
	json.integer("working", GameStat::workPikis);
	for (int kind = 0; kind < Carrot; kind++) json.integer(colourName(kind), GameStat::getMapPikmins(kind));
	json.open("squad_by_colour", '{');
	for (int kind = 0; kind < Carrot; kind++) json.integer(colourName(kind), GameStat::formationPikis.getCount(navi->mNaviIndex, kind));
	json.close('}');
	json.close('}');
}

static void storyJson(Json& json, const Where& at)
{
	if (!playData || !at.mSingle || at.mState < 0) return;
	json.open("save", '{');
	json.integer("slot", sys->mPlayData ? (int)sys->mPlayData->mFileIndex + 1 : 0); // as in goto slot=, 0 for none
	json.integer("pokos", playData->mPokoCount);
	json.integer("cave_pokos", playData->mCavePokoCount);
	json.integer("treasures", playData->mTreasureCount);
	json.boolean("hard", pc_hardmode_active_c() != 0);
	json.boolean("debt_paid", playData->isStoryFlag(STORY_DebtPaid));
	json.integer("spicy", playData->mSprayCount[0]);
	json.integer("bitter", playData->mSprayCount[1]);
	json.open("stored", '{');
	for (int kind = 0; kind < StoredPikiCount; kind++) json.integer(colourName(kind), playData->mPikiContainer.getColorSum(kind));
	json.close('}');
	json.open("areas_open", '[');
	for (int i = 0; i < MAX_LEVELS; i++)
		if (playData->courseOpen(i)) json.str(nullptr, courseName(i));
	json.close(']');
	json.close('}');
}

static void battleJson(Json& json, const Where& at)
{
	if (!at.mVs || at.mState < 0) return;
	json.open("vs", '{');
	json.boolean("versus", gameSystem->isVersusMode());
	json.integer("players", gameSystem->isMultiplayerMode() ? 2 : 1);
	json.integer("stage", gameSystem->isVersusMode() ? at.mVs->mVsStageNum : at.mVs->mChallengeStageNum);
	json.num("time_left", at.mVs->mTimeLimit);
	json.integer("pokos", at.mVs->mPokoCount);
	if (at.mWorld) {
		json.integer("red", GameStat::getMapPikmins(Red));
		json.integer("blue", GameStat::getMapPikmins(Blue));
	}
	json.close('}');
}

static float framesPerSecond()
{
	static u32 sLast     = 0;
	static float sSmooth = 0.0f;
	const u32 now        = OSGetTick();
	const float seconds  = float(u32(now - sLast)) / 40500000.0f; // OSGetTick runs at 40.5 MHz
	sLast                = now;
	if (seconds <= 0.0f || seconds > 5.0f) return sSmooth;
	sSmooth = sSmooth <= 0.0f ? 1.0f / seconds : sSmooth * 0.95f + 0.05f / seconds;
	return sSmooth;
}

void worldTelemetry(Json& json, const Where& at)
{
	const char* movie = nullptr;
	isMoviePlaying(&movie);
	const char* ui = uiName(at);
	Navi* navi     = activeNavi(at);
	const float fps = framesPerSecond();

	json.integer("tick", gPcSectionTicks);
	json.integer("frame", gFrames);
	json.num("fps", fps);
	json.str("scene", sceneName(at));
	char raw[96];
	snprintf(raw, sizeof(raw), "%s/%d", at.mTypeName ? at.mTypeName : "none", at.mState);
	json.str("scene_raw", raw);
	json.boolean("loading", isLoading(at) || jobActive()); // the same in Pikmin 1: a script waits until goto has arrived
	json.boolean("control", hasControl(at));
	json.str("movie", movie);
	json.str("ui", ui);
	selectionJson(json, at, ui);
	json.boolean("ui_loading", screenBusy());

	const bool game = (at.mSingle || at.mVs) && at.mState >= 0;
	const bool story = at.mSingle && at.mState >= 0;
	if (game) json.boolean("paused", gameSystem->paused() || gameSystem->mIsFrozen);
	else json.boolean("paused", false);

	if (story) {
		json.integer("day", gameSystem->mTimeMgr->mDayCount + 1);
		json.num("sun", gameSystem->mTimeMgr->getSunGaugeRatio(), 4);
	} else {
		json.null("day");
		json.null("sun");
	}
	json.str("course", courseName(courseIndex(at)));
	const bool inCave = story && at.mSingle->mInCave && at.mState >= SingleGame::SGS_Load && at.mState <= SingleGame::SGS_Cave;
	if (inCave) {
		char id[5];
		const u32 cave = at.mSingle->getCaveID();
		json.str("cave", caveName(cave) ? caveName(cave) : caveIdText(cave, id));
		json.integer("floor", at.mSingle->mCurrentFloor + 1);
		// The loaded cave knows its own depth. The table is for the loading screen.
		const bool loaded = at.mWorld && at.mState == SingleGame::SGS_Cave;
		json.integer("floors", loaded ? static_cast<RoomMapMgr*>(mapMgr)->mCaveInfo->getFloorMax() : caveFloors(cave));
	} else {
		json.null("cave");
		json.null("floor");
		json.null("floors");
	}

	captainJson(json, "captain", navi);
	if (navi) captainJson(json, "partner", naviMgr->getAt(1 - navi->mNaviIndex));
	else json.null("partner");
	cameraJson(json, navi);
	pikminJson(json, at, navi);
	if (navi && navi->mWhistle) {
		const Vector3f cursor = navi->mWhistle->mPosition;
		json.open("cursor", '[');
		json.num(nullptr, cursor.x);
		json.num(nullptr, cursor.y);
		json.num(nullptr, cursor.z);
		json.close(']');
	} else {
		json.null("cursor");
	}
	storyJson(json, at);
	battleJson(json, at);
}
