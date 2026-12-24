// Shared declarations of the Pikmin 2 play-test plugin (tools/playtest/p2).
//
// Rules for this code:
//  - It runs between two frames, inside SDL_GL_SwapWindow, with the emulated
//    thread turn taken back (Turn below). Loader threads are parked meanwhile.
//  - It never calls the game's rand(): <cstdlib> would bind to the system one,
//    and drawing from the game's generator would change the run.
//  - It never allocates with new. Buffers are static.
#ifndef PLAYTEST_P2_COMMON_H
#define PLAYTEST_P2_COMMON_H

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include "playtest_plugin.h"

#include "types.h"
#include "Vector3.h"

struct Section;
namespace Title {
struct Section;
}
namespace Game {
struct Creature;
struct Navi;
struct Piki;
struct SingleGameSection;
struct VsGameSection;
} // namespace Game

// ---------------------------------------------------------------- text helpers

struct Json {
	char* mOut;
	size_t mCap;
	size_t mLen;
	bool mComma;

	Json(char* out, size_t cap);
	void raw(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
	void key(const char* name); // name may be null inside an array
	void str(const char* name, const char* value);
	void num(const char* name, double value, int digits = 1);
	void integer(const char* name, long value);
	void boolean(const char* name, bool value);
	void null(const char* name);
	void open(const char* name, char bracket);
	void close(char bracket);
};

// Command arguments: words split on blanks, "key=value" words looked up by key.
struct Args {
	enum { kMax = 24 };
	char mText[1024];
	const char* mWord[kMax];
	int mCount;

	explicit Args(const char* line);
	const char* word(int i) const { return i < mCount ? mWord[i] : nullptr; }
	const char* get(const char* key) const; // value of key=value, or null
	bool has(const char* word) const;       // a bare word
	bool number(int i, float* out) const;
	int getInt(const char* key, int fallback) const;
};

struct Reply {
	char* mOut;
	size_t mCap;
	int ok(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
	int error(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
	int retry(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
};

// ------------------------------------------------------------ where the game is

enum SectionKind { SEC_None, SEC_Boot, SEC_Title, SEC_Demo, SEC_Single, SEC_Vs, SEC_Other };

struct Where {
	SectionKind mKind;
	Section* mSection;
	const char* mTypeName; // mangled C++ class name of the section
	Title::Section* mTitle;
	Game::SingleGameSection* mSingle;
	Game::VsGameSection* mVs;
	int mState; // id of the section's state machine, -1 when it has none yet
	bool mWorld; // map, captains and Pikmin exist and no loader builds them
};

Where where();
const char* sceneName(const Where& at);      // telemetry "scene"
const char* uiName(const Where& at);         // open window or menu, or null
bool isLoading(const Where& at);             // load or fade, a black picture is fine
bool isMoviePlaying(const char** nameOut);
bool hasControl(const Where& at);            // the captain obeys the stick
bool screenBusy();                           // a 2D scene is still loading
Game::Navi* activeNavi(const Where& at);     // null unless the world exists
int captainStateName(Game::Navi* navi, const char** nameOut);
int courseIndex(const Where& at);            // 0 to 3, or -1

// ------------------------------------------------------------------ name tables

struct NamedId {
	int mId;
	const char* mName;    // name used in commands and telemetry
	const char* mAliases; // other accepted spellings, separated by '|'
};

int findCourse(const char* text); // index or -1
const char* courseName(int index);
u32 findCave(const char* text); // four letter id or 0
const char* caveName(u32 id);
const char* caveIdText(u32 id, char out[5]);
int caveCourse(u32 id);
int caveFloors(u32 id);
int findColour(const char* text); // Game::EPikiKind or -1
const char* colourName(int kind);
int findHappa(const char* text); // 0 leaf, 1 bud, 2 flower, or -1
int findEnemy(const char* text); // EnemyTypeID or -1
const char* enemyName(int id);   // "Dwarf Red Bulborb"
bool sameName(const char* a, const char* b); // ignores case, blanks and punctuation
bool isNamed(const NamedId& entry, const char* text); // its name or one of its aliases

// ------------------------------------------------------------------------ squad

struct SquadSpec {
	int mCount[7][3]; // colour, leaf/bud/flower
	int mTotal;
	void clear();
	bool parse(const char* text, char* why, size_t cap); // red:40:flower,blue:20
};

int spawnSquad(const Where& at, const SquadSpec& squad); // number born
int callSquad(const Where& at);                          // everybody follows the captain
void moveCaptain(const Where& at, float x, float z, bool withSquad);
float groundY(float x, float z);

// ------------------------------------------------------------------------- jobs

// A job takes many frames ("goto ..."). One at a time.
void jobTick(const Where& at);
void jobTelemetry(Json& json);
int jobStart(const Args& args, Reply& reply);
void jobCancel(const char* why);
bool jobActive();
int runState(const Args& args, Reply& reply); // "state <name>"
void listStates(char* out, size_t cap);

// ------------------------------------------------------- commands and watch list

// "red bulborb,dwarf bulbear": the Piklopedia lists these creatures and no others.
// With apply false it only checks the names. Returns the number, or -1 and why.
int setPiklopedia(const char* list, bool apply, char* why, size_t cap);

int runAction(const Args& args, Reply& reply, const Where& at);
const char* actionHelp();
void watchTelemetry(Json& json, const Where& at);
void worldTelemetry(Json& json, const Where& at);

unsigned long frameCount(); // frames presented since the plugin was loaded

#endif // PLAYTEST_P2_COMMON_H
