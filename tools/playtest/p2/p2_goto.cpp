// "goto": from any screen to a chosen area, cave floor, menu or battle.
//
// Goal driven, no button timeline. Every frame looks at where the game is and
// does the one next thing, always through the game's own state machines:
//   title      the menu result is set as if the row was chosen (TMainTitleMgr)
//   file select the port's Captains screen gets one A through the port's own menu
//              input, then the save is read by the memory card thread
//   area map, cave, stage, Piklopedia, battle: the state change that the screen
//              itself would make after the player's choice
#include "p2_common.h"

#include "BootSection.h"
#include "Dolphin/pad.h"
#include "Game/AIConstants.h"
#include "Game/Data.h"
#include "Game/GameSystem.h"
#include "Game/MapMgr.h"
#include "Game/MemoryCard/Mgr.h"
#include "Game/MemoryCard/PlayerFileInfo.h"
#include "Game/MoviePlayer.h"
#include "Game/Navi.h"
#include "Game/NaviParms.h"
#include "Game/PikiMgr.h"
#include "Game/SingleGame.h"
#include "Game/SingleGameSection.h"
#include "Game/TimeMgr.h"
#include "Game/VsGame.h"
#include "Game/VsGameSection.h"
#include "Game/gamePlayData.h"
#include "Game/gameStages.h"
#include "GameFlow.h"
#include "JSystem/JFramework/JFWDisplay.h"
#include "JSystem/JStudio/TControl.h"
#include "Screen/Game2DMgr.h"
#include "System.h"
#include "Title.h"
#include "ebi/FileSelect.h"
#include "wipe.h"

#include "pc_p2_rules.h"
#include "randomizer/pc_randomizer.h"
#include "settings/pc_settings.h"

extern "C" u32 gPcSectionTicks;
extern "C" bool gPcAutoAdvanceMovieText;
extern "C" void pc_window_input_reset_assignment(void);

using namespace Game;

enum Target {
	T_None,
	T_Title,
	T_TitleMenu,
	T_Options,
	T_Bonus,
	T_HighScore,
	T_Captains,
	T_FileSelect,
	T_Resume,
	T_NewGame,
	T_Map,
	T_Piklopedia,
	T_TreasureHoard,
	T_Stage,
	T_Cave,
	T_VsSelect,
	T_Battle,
	T_ChallengeSelect,
	T_Challenge,
};

static const NamedId kTargets[] = {
	{ T_Title, "title", nullptr },
	{ T_TitleMenu, "title_menu", nullptr },
	{ T_Options, "options", nullptr },
	{ T_Bonus, "bonus", "extras" },
	{ T_HighScore, "high_score", "highscore" },
	{ T_Captains, "captains", "captains_screen" },
	{ T_FileSelect, "file_select", nullptr },
	{ T_Resume, "resume", nullptr },
	{ T_NewGame, "new_game", nullptr },
	{ T_Map, "map", "map_select|area_map" },
	{ T_Piklopedia, "piklopedia", "zukan" },
	{ T_TreasureHoard, "treasure_hoard", nullptr },
	{ T_VsSelect, "vs_select", nullptr },
	{ T_Battle, "battle", "vs" },
	{ T_ChallengeSelect, "challenge_select", nullptr },
	{ T_Challenge, "challenge", nullptr },
};

enum { SLOT_Auto = -1, SLOT_Dev = 100 };

enum JobResult { JOB_Running, JOB_Done, JOB_Failed, JOB_Cancelled };
static const char* const kResults[] = { "running", "done", "failed", "cancelled" };

struct Job {
	bool mActive;
	int mResult; // JobResult
	Target mTarget;
	char mText[256];
	char mStep[32];
	char mNote[200];
	int mSlot; // file of the memory card, 0 based, or one of the SLOT values
	bool mSlotGiven;
	bool mSaveAsked;
	bool mSaveLoaded;
	bool mLaunched;
	bool mSkip;
	int mDay; // 0 keeps the day of the save
	int mCourse;
	u32 mCave;
	int mFloor;
	int mStage; // battle or challenge stage, 0 based
	int mPlayers;
	SquadSpec mSquad;
	char mCreatures[200]; // empty keeps the Piklopedia of the save
	int mHard;            // 1 or 0, -1 keeps the difficulty of the save
	float mSun; // negative: leave the clock alone
	bool mAtGiven;
	float mAt[2];
	int mSettle;
	int mSinceLaunch;
	int mPressWait;
	unsigned long mStartFrame;
	unsigned long mFrames;
	u32 mStartTime;
	float mSeconds;
};
static Job gJob;

bool jobActive() { return gJob.mActive; }

static void setStep(const char* name) { snprintf(gJob.mStep, sizeof(gJob.mStep), "%s", name); }

static void finish(int result, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(gJob.mNote, sizeof(gJob.mNote), fmt, ap);
	va_end(ap);
	gJob.mActive = false;
	gJob.mResult = result;
	printf("[playtest] goto %s: %s (%s) after %lu frames, %.1f s\n", gJob.mText, kResults[result], gJob.mNote, gJob.mFrames, gJob.mSeconds);
	fflush(stdout);
}

#define DONE(...) finish(JOB_Done, __VA_ARGS__)
#define FAIL(...) finish(JOB_Failed, __VA_ARGS__)

void jobCancel(const char* why)
{
	if (gJob.mActive) finish(JOB_Cancelled, "%s", why);
}

// One press in the menus that the port draws. They read SDL input, and this is
// the entry that the port's touch layer uses for the same purpose.
static void pressPortMenu(unsigned short button)
{
	if (gJob.mPressWait > 0) return;
	pc_settings_touch_buttons(button);
	gJob.mPressWait = 15;
}

static bool loadsPending() { return sys->dvdLoadSyncAllNoBlock() != 0; }

// Skips the running cutscene as Start would. True while one runs.
static bool skipMovies()
{
	if (!isMoviePlaying(nullptr)) return false;
	setStep("cutscene");
	if (!gJob.mSkip) return true;
	gPcAutoAdvanceMovieText = true; // a page of text cannot be skipped, only read
	if (moviePlayer->mDemoState == DEMOSTATE_Playing && moviePlayer->mStudioControl && !moviePlayer->mStudioControl->mSuspend)
		moviePlayer->skip();
	return true;
}

// ----------------------------------------------------------------- the save file

static void useBlankSave(bool everythingOpen)
{
	sys->mCardMgr->loadPlayerForNoCard(0); // the path of "play without saving"
	gameSystem->mTimeMgr->mDayCount = 0;
	pc_p2_rules_set_pending(0, 0);
	pc_p2_rules_begin_new_run();
	if (!everythingOpen) return;
	// The developers' own test save: areas, Onions and colours open, every
	// cutscene seen.
	playData->setDevelopSetting(true, true);
	playData->mDoAllowDebugPikiSpawn = false;
	gameSystem->mTimeMgr->mDayCount  = 1;
	for (int kind = 0; kind < StoredPikiCount; kind++) playData->mPikiContainer.getCount(kind, Leaf) = 100;
	for (int i = 0; i < 2; i++) playData->mSprayCount[i] = 10;
}

static void tickSave(ebi::FileSelect::TMgr* files)
{
	if (gJob.mSlot == SLOT_Dev || gJob.mTarget == T_NewGame) {
		useBlankSave(gJob.mTarget != T_NewGame);
		gJob.mSaveLoaded = true;
		return;
	}
	setStep("save_read");
	Game::MemoryCard::Mgr* card = sys->mCardMgr;
	if (!card->isSaveInvalid()) return; // in the game's words: the card thread is busy
	if (!gJob.mSaveAsked) {
		int slot = gJob.mSlot;
		if (slot == SLOT_Auto) { // the file that is furthest in the story
			for (int i = 0; i < 3; i++) {
				if (files->mPlayer.isNewFile(i) || files->mPlayer.isBrokenFile(i)) continue;
				if (slot == SLOT_Auto || files->mPlayer.mPlayers[i].mDay > files->mPlayer.mPlayers[slot].mDay) slot = i;
			}
		}
		if (slot == SLOT_Auto) {
			FAIL("the memory card has no used file: give the run a save fixture or say slot=dev");
			return;
		}
		if (files->mPlayer.isNewFile(slot)) {
			FAIL("file %d of the memory card is empty", slot + 1);
			return;
		}
		gJob.mSlot = slot;
		if (card->loadPlayer(slot)) gJob.mSaveAsked = true;
		return;
	}
	const int status = (int)card->getCardStatus();
	if (status != MemoryCardMgr::MCS_Ready) {
		FAIL("file %d did not load, card status %d", gJob.mSlot + 1, status);
		return;
	}
	gJob.mSaveLoaded = true;
}

// ------------------------------------------------------------- leaving and going

static void openWithFade(SingleGameSection* game)
{
	game->mDisplayWiper = game->mWipeInFader;
	game->mWipeInFader->start(4.0f);
}

static void refreshCaptains()
{
	playData->mDeadNaviID.typeView = 0;
	naviMgr->clearDeadCount();
	if (naviMgr->mNaviParms)
		for (int i = 0; i < 2; i++) playData->mNaviLifeMax[i] = naviMgr->mNaviParms->mNaviParms.mMaxHealth();
}

// Puts away the world of a running stage or cave as the pause menu's exits do.
static void leaveWorld(const Where& at)
{
	SingleGameSection* game = at.mSingle;
	Screen::gGame2DMgr->mScreenMgr->reset();
	gameSystem->resetFlag(GAMESYS_IsGameWorldActive);
	gameSystem->setMoviePause(false, "playtest");
	gameSystem->setPause(false, "playtest", 3);
	if (gJob.mTarget == T_Cave) {
		if (at.mState == SingleGame::SGS_Game) game->saveMainMapSituation(gJob.mCave == 'y_04');
		else game->saveCaveMore();
		return;
	}
	if (at.mState == SingleGame::SGS_Game) game->saveToGeneratorCache(game->mCurrentCourseInfo);
	pikiMgr->forceEnterPikmins(0);
}

static void launch(const Where& at)
{
	setStep("launch");
	if (screenBusy() || loadsPending()) return; // Screen::Mgr::reset panics while a scene loads
	SingleGameSection* game = at.mSingle;
	if (at.mWorld && isMoviePlaying(nullptr)) {
		skipMovies();
		return;
	}
	if (gJob.mDay > 0) gameSystem->mTimeMgr->mDayCount = gJob.mDay - 1;
	// What loading a file with this header byte does (pc_p2_rules.h).
	if (gJob.mHard >= 0) pc_p2_rules_adopt(gJob.mHard ? PC_P2_RULE_HARD : 0);
	refreshCaptains();
	const bool world = at.mWorld;
	if (world) leaveWorld(at);
	if (gJob.mTarget != T_Cave) playData->clearCurrentCave(); // the save may have been made inside one
	gJob.mLaunched = true;

	switch (gJob.mTarget) {
	case T_Map:
	case T_Piklopedia:
	case T_TreasureHoard:
		game->mInCave = false;
		if (world) game->clearHeap();
		game->mFsm->transit(game, SingleGame::SGS_Select, nullptr);
		return;

	case T_Stage: {
		game->mCurrentCourseInfo = stageList->getCourseInfo(gJob.mCourse);
		game->mInCave            = false;
		game->mIsGameStarted     = false;
		if (!playData->courseOpen(gJob.mCourse)) playData->openCourse(gJob.mCourse);
		playData->setPelletZukanOutOfDateAll();
		playData->mTekiStatMgr.setOutOfDateAll();
		openWithFade(game);
		SingleGame::LoadArg arg(SingleGame::MapEnter_NewDay, false, !world, false);
		game->mFsm->transit(game, SingleGame::SGS_Load, &arg);
		return;
	}
	case T_Cave: {
		CourseInfo* course = stageList->getCourseInfo(gJob.mCourse);
		ID32 id(gJob.mCave);
		char* file = course->getCaveinfoFilename_FromID(id);
		if (!file) {
			char text[5];
			FAIL("%s is not a cave of %s", caveIdText(gJob.mCave, text), courseName(gJob.mCourse));
			return;
		}
		if (!playData->courseOpen(gJob.mCourse)) playData->openCourse(gJob.mCourse);
		game->mCurrentCourseInfo = course;
		game->mCurrentFloor      = gJob.mFloor - 1;
		game->mCaveIndex         = gJob.mCave;
		game->mCaveID            = id;
		game->mInCave            = true;
		game->mIsGameStarted     = false;
		snprintf(game->mCaveFilename, sizeof(game->mCaveFilename), "%s", file);
		playData->setSaveFlag(STORYSAVE_Cave, nullptr);
		playData->setCurrentCourse(gJob.mCourse);
		playData->setCurrentCave(id, gJob.mFloor - 1);
		playData->mCaveSaveData.mActiveNaviID = NAVIID_Olimar;
		if (!world) playData->mCaveSaveData.mDayTime = gameSystem->mTimeMgr->pcDayStartTime() + 1.0f;
		PikiContainer& party = playData->mCaveSaveData.mCavePikis;
		if (gJob.mSquad.mTotal == 0 && party.getTotalSum() == 0) {
			// Nobody would fall into the cave, and the game would play the
			// extinction scene. Twenty of each colour.
			for (int kind = 0; kind < StoredPikiCount; kind++) gJob.mSquad.mCount[kind][Flower] = 20;
			gJob.mSquad.mTotal = 100;
		}
		if (gJob.mSquad.mTotal > 0) {
			party.clear();
			for (int kind = 0; kind < PikiColorCount; kind++)
				for (int happa = 0; happa < PikiGrowthStageCount; happa++) party.getCount(kind, happa) = gJob.mSquad.mCount[kind][happa];
		}
		openWithFade(game);
		SingleGame::LoadArg arg(SingleGame::MapEnter_NewDay, true, !world, false);
		game->mFsm->transit(game, SingleGame::SGS_Load, &arg);
		return;
	}
	case T_NewGame: {
		// What MovieState does after the opening film.
		game->mCurrentCourseInfo = stageList->getCourseInfo(0);
		openWithFade(game);
		SingleGame::LoadArg arg(SingleGame::MapEnter_NewGame, false, true, false);
		game->mFsm->transit(game, SingleGame::SGS_Load, &arg);
		return;
	}
	default:
		FAIL("nothing to launch");
	}
}

// Ends the running section. The next one is made from GameFlow's flag, as with
// the port's Speedrun quick reset.
static void restartIn(const Where& at, u32 nextSection)
{
	setStep("section_change");
	GameFlow::mActiveSectionFlag = nextSection;
	if (at.mSingle) at.mSingle->flow_goto_title();
	if (at.mVs) at.mVs->mIsMenuRunning = true;
}

// ------------------------------------------------------------------ per section

static void chooseInTitle(Title::Section* title, int option)
{
	// TMainTitleMgr in Standby with a selected row is how the title section
	// learns the player's choice.
	title->mMainTitleMgr.mSelectedMenuOption = option;
	title->mMainTitleMgr.forceQuit();
}

static void tickTitle(const Where& at)
{
	Title::Section* title = at.mTitle;
	setStep("title");
	if (at.mState == Title::Section::State_Init || !title->mIsMainActive) return;
	switch (gJob.mTarget) {
	case T_Title:
		if (at.mState == Title::Section::State_MainTitle) {
			if (++gJob.mSettle > 120) DONE("title screen"); // it fades in for about 2 s
		} else FAIL("leave %s first", uiName(at) ? uiName(at) : "this menu");
		return;
	case T_TitleMenu:
		if (title->mMainTitleMgr.mState == ebi::TMainTitleMgr::MainMenu) {
			if (++gJob.mSettle > 60) DONE("title menu");
		} else if (at.mState == Title::Section::State_MainTitle) {
			title->startMainMenu(ebi::TMainTitleMgr::Select_Story);
		}
		return;
	case T_Options:
	case T_Bonus:
	case T_HighScore: {
		const int state = gJob.mTarget == T_Options ? Title::Section::State_Options
		                : gJob.mTarget == T_Bonus   ? Title::Section::State_Bonus
		                                            : Title::Section::State_HiScore;
		if (at.mState == state) {
			if (++gJob.mSettle > 90) DONE("%s", uiName(at));
		} else if (at.mState == Title::Section::State_MainTitle && !loadsPending()) {
			chooseInTitle(title, gJob.mTarget == T_Options ? ebi::TMainTitleMgr::Select_Options
			                     : gJob.mTarget == T_Bonus ? ebi::TMainTitleMgr::Select_Bonus
			                                               : ebi::TMainTitleMgr::Select_HiScore);
		}
		return;
	}
	default:
		break;
	}
	if (at.mState != Title::Section::State_MainTitle) {
		FAIL("leave %s first", uiName(at) ? uiName(at) : "this menu");
		return;
	}
	int option = ebi::TMainTitleMgr::Select_Story;
	if (gJob.mTarget == T_VsSelect || gJob.mTarget == T_Battle) option = ebi::TMainTitleMgr::Select_Vs;
	if (gJob.mTarget == T_ChallengeSelect || gJob.mTarget == T_Challenge) option = ebi::TMainTitleMgr::Select_Challenge;
	chooseInTitle(title, option);
}

static void tickFileSelect(const Where& at)
{
	SingleGameSection* game     = at.mSingle;
	SingleGame::FileState* file = static_cast<SingleGame::FileState*>(game->mCurrentState);
	setStep("file_select");
	if (!file->mMainHeap || file->mIsNotInitialized || !file->mFSMgr) return;
	if (pc_erased_notice_active()) {
		pressPortMenu(PAD_BUTTON_A);
		return;
	}
	if (pc_captain_select_active()) {
		setStep("captains");
		if (gJob.mTarget == T_Captains) {
			if (++gJob.mSettle > 30) DONE("Captains screen");
			return;
		}
		pressPortMenu(PAD_BUTTON_A); // the cursor starts on Start
		return;
	}
	if (gJob.mTarget == T_Captains) {
		FAIL("the Captains screen is already past");
		return;
	}
	ebi::FileSelect::TMgr* files = file->mFSMgr;
	const int state              = files->getStateID();
	const bool blank             = gJob.mSlot == SLOT_Dev || gJob.mTarget == T_NewGame;
	if (state == ebi::FileSelect::FSSTATE_CardError && !blank) {
		if (++gJob.mSettle > 60) FAIL("memory card message: the run has no usable Pikmin2_SaveData");
		return;
	}
	if (state != ebi::FileSelect::FSState_ScreenFileSelect && !(blank && state == ebi::FileSelect::FSSTATE_CardError)) return;
	if (gJob.mTarget == T_FileSelect) {
		if (files->mMgrFS.mMainScreen.isWaitScreen() && ++gJob.mSettle > 30) DONE("file select");
		return;
	}
	if (!gJob.mSaveLoaded) {
		tickSave(files);
		return;
	}
	if (gJob.mTarget == T_Resume) {
		if (gJob.mLaunched) return;
		gJob.mLaunched = true;
		files->goEnd_(ebi::FileSelect::TMgr::End_StartGame);
		return;
	}
	launch(at);
}

static void tickMap(const Where& at)
{
	SingleGameSection* game         = at.mSingle;
	SingleGame::SelectState* select = static_cast<SingleGame::SelectState*>(game->mCurrentState);
	setStep("area_map");
	if (select->mState != SingleGame::SelectState::SELECTSTATE_Draw || !select->mWMapHeap) return;
	if (gJob.mTarget == T_Map || gJob.mTarget == T_Resume) {
		if (++gJob.mSettle > 180) DONE("area map"); // the areas appear one after the other
		return;
	}
	if (gJob.mTarget == T_Piklopedia || gJob.mTarget == T_TreasureHoard) {
		if (++gJob.mSettle < 30 || loadsPending()) return;
		char why[120];
		if (gJob.mCreatures[0]) setPiklopedia(gJob.mCreatures, true, why, sizeof(why));
		SingleGame::ZukanState::Arg arg;
		arg.mStartMode   = gJob.mTarget == T_Piklopedia ? SingleGame::ZukanType_Enemy : SingleGame::ZukanType_Item;
		arg.mCourseIndex = gJob.mCourse;
		gJob.mSettle     = 0;
		gJob.mLaunched   = true;
		game->mFsm->transit(game, SingleGame::SGS_Zukan, &arg);
		return;
	}
	launch(at);
}

static void applyAtArrival(const Where& at)
{
	if (gJob.mTarget == T_Cave) callSquad(at);
	else if (gJob.mSquad.mTotal > 0) spawnSquad(at, gJob.mSquad);
	if (gJob.mSun >= 0.0f && gJob.mTarget != T_Cave)
		gameSystem->mTimeMgr->setTime(gameSystem->mTimeMgr->pcDayStartTime()
		                              + gJob.mSun * (gameSystem->mTimeMgr->pcDayEndTime() - gameSystem->mTimeMgr->pcDayStartTime()));
	if (gJob.mAtGiven) moveCaptain(at, gJob.mAt[0], gJob.mAt[1], true);
}

static void tickWorld(const Where& at)
{
	if (skipMovies()) {
		gJob.mSettle = 0;
		return;
	}
	setStep("arrive");
	if (!at.mWorld || !gameSystem->isFlag(GAMESYS_IsPlaying) || gameSystem->paused() || uiName(at)) {
		gJob.mSettle = 0;
		return;
	}
	if (gJob.mSettle == 0) applyAtArrival(at);
	if (++gJob.mSettle < 20) return;
	if (at.mState == SingleGame::SGS_Cave) {
		const u32 cave = at.mSingle->getCaveID();
		DONE("%s floor %d", caveName(cave) ? caveName(cave) : "cave", at.mSingle->mCurrentFloor + 1);
	} else {
		DONE("%s day %d", courseName(courseIndex(at)), gameSystem->mTimeMgr->mDayCount + 1);
	}
}

static bool needsFileSelect() { return gJob.mSlotGiven && !gJob.mSaveLoaded; }

static void tickStory(const Where& at)
{
	const Target target = gJob.mTarget;
	if (target == T_VsSelect || target == T_Battle) return restartIn(at, GameFlow::SN_VSGame);
	if (target == T_ChallengeSelect || target == T_Challenge) return restartIn(at, GameFlow::SN_ChallengeGame);
	if (target <= T_HighScore) return restartIn(at, GameFlow::SN_MainTitle);

	const bool files = target == T_Captains || target == T_FileSelect || target == T_Resume || target == T_NewGame;
	if (at.mState != SingleGame::SGS_File && !gJob.mLaunched && (files || needsFileSelect()))
		return restartIn(at, GameFlow::SN_SingleGame);

	switch (at.mState) {
	case SingleGame::SGS_File: return tickFileSelect(at);
	case SingleGame::SGS_Select: return tickMap(at);
	case SingleGame::SGS_Load: return setStep("loading");
	case SingleGame::SGS_Zukan: {
		SingleGame::ZukanState* zukan = static_cast<SingleGame::ZukanState*>(at.mSingle->mCurrentState);
		setStep("piklopedia");
		if (target != T_Piklopedia && target != T_TreasureHoard) return restartIn(at, GameFlow::SN_SingleGame);
		const bool enemies = zukan->mCurrMode == SingleGame::ZukanState::ModeTeki;
		const bool items   = zukan->mCurrMode == SingleGame::ZukanState::ModePellet;
		if (zukan->mDoDraw && !screenBusy() && (target == T_Piklopedia ? enemies : items) && ++gJob.mSettle > 60)
			DONE("%s", target == T_Piklopedia ? "Piklopedia" : "Treasure Hoard");
		return;
	}
	case SingleGame::SGS_Game:
	case SingleGame::SGS_Cave:
		if (gJob.mLaunched) return tickWorld(at);
		return launch(at);
	default:
		// Day end, results and films run to their end by themselves or need the
		// player. Starting over is always possible.
		if (!gJob.mLaunched) return restartIn(at, GameFlow::SN_SingleGame);
		setStep("cutscene");
		skipMovies();
	}
}

static void launchBattle(const Where& at)
{
	VsGameSection* vs = at.mVs;
	VsGame::LoadArg arg(0, 0, false);
	if (gameSystem->isVersusMode()) {
		VsGame::StageData* data = vs->mVsStageList->getStageData(gJob.mStage);
		if (!data) {
			FAIL("no battle stage %d", gJob.mStage + 1);
			return;
		}
		vs->mVsStageData = data;
		vs->mVsStageNum  = gJob.mStage;
		snprintf(vs->mCaveInfoFilename, sizeof(vs->mCaveInfoFilename), "%s", data->mCaveInfoFilename);
		snprintf(vs->mEditFilename, sizeof(vs->mEditFilename), "%s", data->mStageLayoutFilePath);
		vs->mContainer1 = data->mPikiContainer;
		playData->setDopeCount(0, data->mStartNumSpicy);
		playData->setDopeCount(1, data->mStartNumBitter);
		vs->mTimeLimit = 0.999f + data->mTimeLimit;
	} else {
		ChallengeGame::StageData* data = vs->mChallengeStageList->getStageData(gJob.mStage);
		if (!data) {
			FAIL("no challenge stage %d", gJob.mStage + 1);
			return;
		}
		gameSystem->mMode       = gJob.mPlayers == 2 ? GSM_TWO_PLAYER_CHALLENGE : GSM_ONE_PLAYER_CHALLENGE;
		vs->mChallengeStageData = data;
		vs->mChallengeStageNum  = gJob.mStage;
		snprintf(vs->mCaveInfoFilename, sizeof(vs->mCaveInfoFilename), "%s", data->mCaveInfoFilename);
		vs->mContainer1 = data->mPikiContainer;
		playData->setDopeCount(0, data->mStartNumSpicy);
		playData->setDopeCount(1, data->mStartNumBitter);
		vs->mTimeLimit = 0.0f;
	}
	gJob.mLaunched = true;
	gJob.mSettle   = 0;
	vs->mFsm->transit(vs, VsGame::VGS_Load, &arg);
}

static void tickVersus(const Where& at)
{
	const Target target = gJob.mTarget;
	const bool battle   = target == T_VsSelect || target == T_Battle;
	const bool duel     = target == T_ChallengeSelect || target == T_Challenge;
	if (!battle && !duel) return restartIn(at, target <= T_HighScore ? GameFlow::SN_MainTitle : GameFlow::SN_SingleGame);
	if (battle != at.mVs->mIsVersusMode) return restartIn(at, battle ? GameFlow::SN_VSGame : GameFlow::SN_ChallengeGame);

	switch (at.mState) {
	case VsGame::VGS_Title: {
		VsGame::TitleState* title = static_cast<VsGame::TitleState*>(at.mVs->mCurrentState);
		if (pc_captain_select_active()) {
			setStep("captains");
			pressPortMenu(PAD_BUTTON_A);
			return;
		}
		setStep("stage_select");
		if (title->mTitleStage != VsGame::TitleState::VSTITLE_Display || !uiName(at) || screenBusy()) return;
		if (++gJob.mSettle < 60) return;
		if (target == T_VsSelect || target == T_ChallengeSelect) return DONE("%s", uiName(at));
		if (!loadsPending()) launchBattle(at);
		return;
	}
	case VsGame::VGS_Load: {
		setStep("loading");
		VsGame::LoadState* load = static_cast<VsGame::LoadState*>(at.mVs->mCurrentState);
		// The battle's title card waits 15 s for A once everything is loaded.
		if (load->mIsLoadStarted && load->mDvdThreadCommand.mMode == DvdThreadCommand::CM_Completed) load->mAutoStartTime = 0.0f;
		return;
	}
	case VsGame::VGS_Game:
	case VsGame::VGS_VS: {
		if (!gJob.mLaunched) return restartIn(at, battle ? GameFlow::SN_VSGame : GameFlow::SN_ChallengeGame);
		if (skipMovies()) return;
		setStep("ready_go");
		VsGame::GameState* game = static_cast<VsGame::GameState*>(at.mVs->mCurrentState);
		if (game->isFlag(VsGame::VSGS_ReadyGoOpen) || gameSystem->paused() || !gameSystem->isFlag(GAMESYS_IsPlaying) || uiName(at)) return;
		if (gJob.mSettle++ == 0 && gJob.mSquad.mTotal > 0) spawnSquad(at, gJob.mSquad);
		if (gJob.mSettle > 20) DONE("%s stage %d", battle ? "battle" : "challenge", gJob.mStage + 1);
		return;
	}
	default:
		return restartIn(at, battle ? GameFlow::SN_VSGame : GameFlow::SN_ChallengeGame);
	}
}

static void tickBoot(const Where& at)
{
	setStep("boot");
	BootSection* boot = static_cast<BootSection*>(at.mSection);
	// The USA disc waits for a button on its health warning. The port's own
	// "Skip Health & Safety Screen" option goes to the same state.
	if (boot->mStateID == BootSection::SID_InitNintendoLogo) boot->setMode(BootSection::SID_NintendoLogo);
}

void jobTick(const Where& at)
{
	if (!gJob.mActive) return;
	gJob.mFrames  = frameCount() - gJob.mStartFrame;
	gJob.mSeconds = float(u32(OSGetTick() - gJob.mStartTime)) / 40500000.0f;
	if (gJob.mPressWait > 0) gJob.mPressWait--;
	switch (at.mKind) {
	case SEC_Boot: return tickBoot(at);
	case SEC_Title: return tickTitle(at);
	case SEC_Single:
		if (at.mState >= 0 && at.mSection->mIsMainActive) return tickStory(at);
		return setStep("section_load");
	case SEC_Vs:
		if (at.mState >= 0 && at.mSection->mIsMainActive) return tickVersus(at);
		return setStep("section_load");
	case SEC_Demo: return FAIL("the attract film runs; the title was left alone for 43 s");
	default: return setStep("section_load");
	}
}

void jobTelemetry(Json& json)
{
	if (!gJob.mText[0]) {
		json.null("job");
		return;
	}
	json.open("job", '{');
	json.str("cmd", gJob.mText);
	json.str("status", kResults[gJob.mResult]);
	json.str("step", gJob.mStep);
	json.str("note", gJob.mNote);
	json.integer("frames", (long)gJob.mFrames);
	json.num("seconds", gJob.mSeconds, 1);
	json.close('}');
	// The runner ends the scenario with this text.
	if (gJob.mResult == JOB_Failed) json.str("goto_error", gJob.mNote);
}

// ---------------------------------------------------------------------- parsing

static bool parseSlot(const char* text)
{
	gJob.mSlotGiven = true;
	if (strcasecmp(text, "dev") == 0) {
		gJob.mSlot = SLOT_Dev;
		return true;
	}
	if (strcasecmp(text, "auto") == 0) {
		gJob.mSlot = SLOT_Auto;
		return true;
	}
	const int file = atoi(text);
	if (file < 1 || file > 3) return false;
	gJob.mSlot = file - 1;
	return true;
}

int jobStart(const Args& args, Reply& reply)
{
	if (gJob.mActive) return reply.retry("another goto is running: %s (step %s)", gJob.mText, gJob.mStep);
	memset(&gJob, 0, sizeof(gJob));
	gJob.mSlot    = SLOT_Auto;
	gJob.mSkip    = args.getInt("skip", 1) != 0;
	gJob.mDay     = args.getInt("day", 0);
	gJob.mStage   = args.getInt("stage_no", 1) - 1;
	gJob.mPlayers = args.getInt("players", 1);
	gJob.mSun     = -1.0f;
	gJob.mHard    = args.getInt("hard", -1);
	gJob.mSquad.clear();
	for (int i = 1; i < args.mCount; i++) {
		const size_t used = strlen(gJob.mText);
		snprintf(gJob.mText + used, sizeof(gJob.mText) - used, "%s%s", used ? " " : "", args.mWord[i]);
	}

	if (const char* cave = args.get("cave")) {
		gJob.mTarget = T_Cave;
		gJob.mCave   = findCave(cave);
		if (!gJob.mCave) return reply.error("no cave named %s", cave);
		gJob.mCourse      = caveCourse(gJob.mCave);
		const char* floor = args.get("floor");
		const int floors  = caveFloors(gJob.mCave);
		gJob.mFloor       = !floor ? 1 : strcasecmp(floor, "last") == 0 ? floors : atoi(floor);
		if (gJob.mFloor < 1 || gJob.mFloor > floors) return reply.error("%s has floors 1 to %d", caveName(gJob.mCave), floors);
	} else if (const char* stage = args.get("stage")) {
		gJob.mTarget = T_Stage;
		gJob.mCourse = findCourse(stage);
		if (gJob.mCourse < 0) return reply.error("no area named %s", stage);
	} else if (args.mCount > 1) { // goto piklopedia, or goto scene=piklopedia
		const char* name = args.get("scene") ? args.get("scene") : args.mWord[1];
		for (const auto& target : kTargets)
			if (isNamed(target, name)) gJob.mTarget = (Target)target.mId;
	}
	if (gJob.mTarget == T_None) {
		gJob.mText[0] = 0;
		return reply.error("goto needs stage=<area>, cave=<cave> or a screen name. See help");
	}
	if (gJob.mDay < 0 || gJob.mDay > 9999) return reply.error("day must be 1 or more");
	if (const char* slot = args.get("slot"))
		if (!parseSlot(slot)) return reply.error("slot is 1, 2, 3, auto or dev");
	if (const char* squad = args.get("squad")) {
		char why[120];
		if (!gJob.mSquad.parse(squad, why, sizeof(why))) return reply.error("squad: %s", why);
	}
	if (const char* list = args.get("creatures")) {
		char why[120];
		if (gJob.mTarget != T_Piklopedia) return reply.error("creatures= belongs to goto piklopedia");
		if (setPiklopedia(list, false, why, sizeof(why)) < 0) return reply.error("creatures: %s", why);
		if (strlen(list) >= sizeof(gJob.mCreatures)) return reply.error("creatures: the list is too long");
		snprintf(gJob.mCreatures, sizeof(gJob.mCreatures), "%s", list);
	}
	if (const char* sun = args.get("sun")) {
		gJob.mSun = strtof(sun, nullptr);
		if (!(gJob.mSun >= 0.0f && gJob.mSun <= 1.0f)) return reply.error("sun is 0 to 1");
	}
	if (const char* spot = args.get("at")) {
		if (sscanf(spot, "%f,%f", &gJob.mAt[0], &gJob.mAt[1]) != 2) return reply.error("at=<x>,<z>");
		gJob.mAtGiven = true;
	}
	gJob.mActive     = true;
	gJob.mStartFrame = frameCount();
	gJob.mStartTime  = OSGetTick();
	setStep("start");
	return reply.ok("going to %s; telemetry job.status tells when it is done", gJob.mText);
}

// ----------------------------------------------------------------- named states

static const struct {
	const char* mName;
	const char* mGoto;
	const char* mWhat;
} kStates[] = {
	{ "title", "title", "title screen" },
	{ "title_menu", "title_menu", "title menu with Story chosen" },
	{ "options", "options", "options of the title menu" },
	{ "captains", "captains", "the port's Captains screen" },
	{ "file_select", "file_select", "file select" },
	{ "new_game", "new_game", "day 1 after the crash landing" },
	{ "area_map", "map", "area map of the save" },
	{ "piklopedia", "piklopedia", "Piklopedia, enemies" },
	{ "treasure_hoard", "treasure_hoard", "Piklopedia, treasures" },
	{ "valley_of_repose", "stage=valley_of_repose squad=red:50:flower", "Valley of Repose" },
	{ "awakening_wood", "stage=awakening_wood squad=red:50:flower", "Awakening Wood" },
	{ "perplexing_pool", "stage=perplexing_pool squad=blue:50:flower", "Perplexing Pool" },
	{ "wistful_wild", "stage=wistful_wild squad=red:50:flower", "Wistful Wild" },
	{ "late_day", "stage=awakening_wood squad=red:20 sun=0.9", "Awakening Wood just before the sunset warning" },
	{ "cave_first", "cave=emergence_cave floor=1 squad=red:50:flower", "Emergence Cave floor 1" },
	{ "cave_wfg", "cave=white_flower_garden floor=1", "White Flower Garden floor 1" },
	{ "cave_hob", "cave=hole_of_beasts floor=1", "Hole of Beasts floor 1" },
	{ "cave_last", "cave=hole_of_beasts floor=last", "Hole of Beasts, last floor with its geyser" },
	{ "waterwraith", "cave=submerged_castle floor=1 squad=blue:50:flower", "Submerged Castle floor 1" },
	{ "vs_select", "vs_select", "2-Player Battle stage select" },
	{ "battle", "battle", "2-Player Battle, stage 1" },
	{ "challenge_select", "challenge_select", "Challenge Mode stage select" },
	{ "challenge", "challenge", "Challenge Mode, stage 1" },
};

int runState(const Args& args, Reply& reply)
{
	const char* name = args.word(1);
	for (const auto& state : kStates) {
		if (!name || strcasecmp(state.mName, name) != 0) continue;
		// Extra words are passed on: state piklopedia slot=dev
		char line[512];
		int used = snprintf(line, sizeof(line), "goto %s", state.mGoto);
		for (int i = 2; i < args.mCount && used < (int)sizeof(line); i++) used += snprintf(line + used, sizeof(line) - used, " %s", args.mWord[i]);
		const Args full(line);
		return jobStart(full, reply);
	}
	return reply.error("no state named %s. help lists them", name ? name : "");
}

void listStates(char* out, size_t cap)
{
	size_t used = 0;
	for (const auto& state : kStates)
		if (used < cap) used += snprintf(out + used, cap - used, "state %s  # %s\n", state.mName, state.mWhat);
}
