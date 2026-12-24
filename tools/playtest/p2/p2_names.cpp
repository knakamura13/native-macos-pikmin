// Names of areas, caves, Pikmin and enemies, and the text helpers.
#include "p2_common.h"

#include "Game/Piki.h"

// ---------------------------------------------------------------- text helpers

Json::Json(char* out, size_t cap)
    : mOut(out)
    , mCap(cap)
    , mLen(0)
    , mComma(false)
{
	if (cap) out[0] = 0;
}

void Json::raw(const char* fmt, ...)
{
	if (mLen >= mCap) return;
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(mOut + mLen, mCap - mLen, fmt, ap);
	va_end(ap);
	if (n > 0) mLen += (size_t)n;
}

void Json::key(const char* name)
{
	if (mComma) raw(",");
	mComma = true;
	if (name) raw("\"%s\":", name);
}

void Json::str(const char* name, const char* value)
{
	if (!value) {
		null(name);
		return;
	}
	key(name);
	raw("\"");
	for (const unsigned char* p = (const unsigned char*)value; *p; ++p) {
		if (*p == '"' || *p == '\\') raw("\\%c", *p);
		else if (*p < 0x20 || *p >= 0x7f) raw("?"); // names in Shift-JIS are of no use here
		else raw("%c", *p);
	}
	raw("\"");
}

void Json::num(const char* name, double value, int digits)
{
	key(name);
	if (std::isfinite(value)) raw("%.*f", digits, value);
	else raw("null");
}

void Json::integer(const char* name, long value)
{
	key(name);
	raw("%ld", value);
}

void Json::boolean(const char* name, bool value)
{
	key(name);
	raw(value ? "true" : "false");
}

void Json::null(const char* name)
{
	key(name);
	raw("null");
}

void Json::open(const char* name, char bracket)
{
	key(name);
	raw("%c", bracket);
	mComma = false;
}

void Json::close(char bracket)
{
	raw("%c", bracket);
	mComma = true;
}

Args::Args(const char* line)
    : mCount(0)
{
	snprintf(mText, sizeof(mText), "%s", line ? line : "");
	char* save = nullptr;
	for (char* word = strtok_r(mText, " \t\r\n", &save); word && mCount < kMax; word = strtok_r(nullptr, " \t\r\n", &save))
		mWord[mCount++] = word;
}

const char* Args::get(const char* key) const
{
	const size_t n = strlen(key);
	for (int i = 1; i < mCount; i++)
		if (strncmp(mWord[i], key, n) == 0 && mWord[i][n] == '=') return mWord[i] + n + 1;
	return nullptr;
}

bool Args::has(const char* word) const
{
	for (int i = 1; i < mCount; i++)
		if (strcasecmp(mWord[i], word) == 0) return true;
	return false;
}

bool Args::number(int i, float* out) const
{
	if (i >= mCount) return false;
	char* end     = nullptr;
	const float v = strtof(mWord[i], &end);
	if (end == mWord[i] || *end || !std::isfinite(v)) return false;
	*out = v;
	return true;
}

int Args::getInt(const char* key, int fallback) const
{
	const char* value = get(key);
	if (!value) return fallback;
	char* end    = nullptr;
	const long v = strtol(value, &end, 10);
	return end == value || *end ? fallback : (int)v;
}

static int fill(char* out, size_t cap, const char* fmt, va_list ap)
{
	if (cap) vsnprintf(out, cap, fmt, ap);
	return 0;
}

int Reply::ok(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fill(mOut, mCap, fmt, ap);
	va_end(ap);
	return PT_OK;
}

int Reply::error(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fill(mOut, mCap, fmt, ap);
	va_end(ap);
	return PT_ERROR;
}

int Reply::retry(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fill(mOut, mCap, fmt, ap);
	va_end(ap);
	return PT_RETRY;
}

// ------------------------------------------------------------------ name tables

bool sameName(const char* a, const char* b)
{
	if (!a || !b) return false;
	for (;;) {
		while (*a && !isalnum((unsigned char)*a)) a++;
		while (*b && !isalnum((unsigned char)*b)) b++;
		if (!*a || !*b) return !*a && !*b;
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
		a++;
		b++;
	}
}

static bool matches(const NamedId& entry, const char* text)
{
	if (sameName(entry.mName, text)) return true;
	char alias[64];
	for (const char* p = entry.mAliases; p && *p;) {
		const char* bar = strchr(p, '|');
		const size_t n  = bar ? size_t(bar - p) : strlen(p);
		snprintf(alias, sizeof(alias), "%.*s", (int)n, p);
		if (sameName(alias, text)) return true;
		p = bar ? bar + 1 : nullptr;
	}
	return false;
}

static const NamedId* find(const NamedId* table, int count, const char* text)
{
	if (!text || !*text) return nullptr;
	for (int i = 0; i < count; i++)
		if (matches(table[i], text)) return &table[i];
	return nullptr;
}

static const char* nameOf(const NamedId* table, int count, int id)
{
	for (int i = 0; i < count; i++)
		if (table[i].mId == id) return table[i].mName;
	return nullptr;
}

#define COUNT(table) int(sizeof(table) / sizeof(table[0]))

// Order of user/Abe/stages.txt.
static const NamedId kCourses[] = {
	{ 0, "valley_of_repose", "tutorial|valley|vor|0" },
	{ 1, "awakening_wood", "forest|wood|aw|1" },
	{ 2, "perplexing_pool", "yakushima|pool|pp|2" },
	{ 3, "wistful_wild", "last|wild|ww|3" },
};

int findCourse(const char* text)
{
	const NamedId* e = find(kCourses, COUNT(kCourses), text);
	return e ? e->mId : -1;
}
const char* courseName(int index) { return nameOf(kCourses, COUNT(kCourses), index); }

// Floor counts from {c000} of user/Mukki/mapunits/caveinfo/*.txt.
static const struct {
	u32 mId;
	int mCourse;
	int mFloors;
	const char* mName;
	const char* mAliases;
} kCaves[] = {
	{ 't_01', 0, 2, "emergence_cave", "ec" },       { 't_02', 0, 9, "subterranean_complex", "scx" },
	{ 't_03', 0, 8, "frontier_cavern", "fc" },      { 'f_01', 1, 5, "hole_of_beasts", "hob" },
	{ 'f_02', 1, 5, "white_flower_garden", "wfg" }, { 'f_03', 1, 7, "bulblax_kingdom", "bk" },
	{ 'f_04', 1, 7, "snagret_hole", "sh" },         { 'y_01', 2, 5, "citadel_of_spiders", "cos" },
	{ 'y_02', 2, 6, "gluttons_kitchen", "gk" },     { 'y_03', 2, 7, "shower_room", "sr" },
	{ 'y_04', 2, 5, "submerged_castle", "sc" },     { 'l_01', 3, 10, "cavern_of_chaos", "coc" },
	{ 'l_02', 3, 15, "hole_of_heroes", "hoh" },     { 'l_03', 3, 14, "dream_den", "dd" },
};

const char* caveIdText(u32 id, char out[5])
{
	out[0] = char(id >> 24);
	out[1] = char(id >> 16);
	out[2] = char(id >> 8);
	out[3] = char(id);
	out[4] = 0;
	return out;
}

u32 findCave(const char* text)
{
	for (const auto& cave : kCaves) {
		char id[5];
		const NamedId entry = { 0, cave.mName, cave.mAliases };
		if (matches(entry, text) || (text && strcasecmp(caveIdText(cave.mId, id), text) == 0)) return cave.mId;
	}
	return 0;
}
const char* caveName(u32 id)
{
	for (const auto& cave : kCaves)
		if (cave.mId == id) return cave.mName;
	return nullptr;
}
int caveCourse(u32 id)
{
	for (const auto& cave : kCaves)
		if (cave.mId == id) return cave.mCourse;
	return -1;
}
int caveFloors(u32 id)
{
	for (const auto& cave : kCaves)
		if (cave.mId == id) return cave.mFloors;
	return 0;
}

static const NamedId kColours[] = {
	{ Game::Blue, "blue", "b" },     { Game::Red, "red", "r" },     { Game::Yellow, "yellow", "y" },
	{ Game::Purple, "purple", "p" }, { Game::White, "white", "w" }, { Game::Bulbmin, "bulbmin", "m" },
	{ Game::Carrot, "carrot", "pikpik" },
};
int findColour(const char* text)
{
	const NamedId* e = find(kColours, COUNT(kColours), text);
	return e ? e->mId : -1;
}
const char* colourName(int kind) { return nameOf(kColours, COUNT(kColours), kind); }

static const NamedId kHappas[] = { { 0, "leaf", "l" }, { 1, "bud", "" }, { 2, "flower", "f" } };
int findHappa(const char* text)
{
	const NamedId* e = find(kHappas, COUNT(kHappas), text);
	return e ? e->mId : -1;
}

void SquadSpec::clear()
{
	memset(mCount, 0, sizeof(mCount));
	mTotal = 0;
}

bool SquadSpec::parse(const char* text, char* why, size_t cap)
{
	char copy[256];
	snprintf(copy, sizeof(copy), "%s", text);
	char* save = nullptr;
	for (char* part = strtok_r(copy, ",", &save); part; part = strtok_r(nullptr, ",", &save)) {
		char* inner       = nullptr;
		const char* name  = strtok_r(part, ":", &inner);
		const char* count = strtok_r(nullptr, ":", &inner);
		const char* stage = strtok_r(nullptr, ":", &inner);
		const int kind    = findColour(name);
		const int happa   = stage ? findHappa(stage) : 0;
		const int n       = count ? atoi(count) : 0;
		if (kind < 0) return snprintf(why, cap, "no colour named %s", name ? name : "?"), false;
		if (happa < 0) return snprintf(why, cap, "%s is not leaf, bud or flower", stage), false;
		if (n < 1 || n > 500) return snprintf(why, cap, "how many %s? 1 to 500", name), false;
		mCount[kind][happa] += n;
		mTotal += n;
	}
	if (mTotal == 0) snprintf(why, cap, "write colour:count:leaf|bud|flower, separated by commas");
	return mTotal > 0;
}

// From the comments of include/Game/enemyInfo.h.
static const NamedId kEnemies[] = {
	{ 0, "Pellet Posy", "Pelplant" },
	{ 1, "Dwarf Red Bulborb", "Kochappy" },
	{ 2, "Red Bulborb", "Chappy" },
	{ 3, "Lapis Lazuli Candypop Bud", "BluePom" },
	{ 4, "Crimson Candypop Bud", "RedPom" },
	{ 5, "Golden Candypop Bud", "YellowPom" },
	{ 6, "Violet Candypop Bud", "BlackPom" },
	{ 7, "Ivory Candypop Bud", "WhitePom" },
	{ 8, "Queen Candypop Bud", "RandPom" },
	{ 9, "Iridescent Flint Beetle", "Kogane" },
	{ 10, "Iridescent Glint Beetle", "Wealthy" },
	{ 11, "Doodlebug", "Fart" },
	{ 12, "Female Sheargrub", "UjiA" },
	{ 13, "Male Sheargrub", "UjiB" },
	{ 14, "Shearwig", "Tobi" },
	{ 15, "Cloaking Burrow-nit", "Armor" },
	{ 16, "Honeywisp", "Qurione" },
	{ 17, "Yellow Wollywog", "Frog" },
	{ 18, "Wollywog", "MaroFrog" },
	{ 19, "Falling boulder", "Rock" },
	{ 20, "Fire geyser", "Hiba" },
	{ 21, "Gas pipe", "GasHiba" },
	{ 22, "Electrical wire", "ElecHiba" },
	{ 23, "Swooping Snitchbug", "Sarai" },
	{ 24, "Fiery Blowhog", "Tank" },
	{ 25, "Watery Blowhog", "Wtank" },
	{ 26, "Water Dumple", "Catfish" },
	{ 27, "Wogpole", "Tadpole" },
	{ 28, "Anode Beetle", "ElecBug" },
	{ 29, "Puffy Blowhog", "Mar" },
	{ 30, "Empress Bulblax", "Queen" },
	{ 31, "Bulborb Larva", "Baby" },
	{ 32, "Bumbling Snitchbug", "Demon" },
	{ 33, "Fiery Bulblax", "FireChappy" },
	{ 34, "Burrowing Snagret", "SnakeCrow" },
	{ 35, "Spotty Bulbear", "KumaChappy" },
	{ 36, "Bomb-rock", "Bomb" },
	{ 37, "Egg", "Egg" },
	{ 38, "Breadbug", "PanModoki" },
	{ 39, "Breadbug Nest", "PanModokiNest" },
	{ 40, "Giant Breadbug", "OoPanModoki" },
	{ 41, "Antenna Beetle", "Fuefuki" },
	{ 42, "Orange Bulborb", "BlueChappy" },
	{ 43, "Hairy Bulborb", "YellowChappy" },
	{ 44, "Dwarf Orange Bulborb", "BlueKochappy" },
	{ 45, "Snow Bulborb", "YellowKochappy" },
	{ 46, "Dandelion", "Tanpopo" },
	{ 47, "Clover", "Clover" },
	{ 48, "Common Glowcap", "HikariKinoko" },
	{ 49, "Figwort (red small)", "Ooinu_s" },
	{ 50, "Figwort (red large)", "Ooinu_l" },
	{ 51, "Shoot (small)", "Wakame_s" },
	{ 52, "Shoot (large)", "Wakame_l" },
	{ 53, "Emperor Bulblax", "KingChappy" },
	{ 54, "Mamuta", "Miulin" },
	{ 55, "Withering Blowhog", "Hanachirashi" },
	{ 56, "Beady Long Legs", "Damagumo" },
	{ 57, "Lesser Spotted Jellyfloat", "Kurage" },
	{ 58, "Careening Dirigibug", "BombSarai" },
	{ 59, "Fiery Dweevil", "FireOtakara" },
	{ 60, "Caustic Dweevil", "WaterOtakara" },
	{ 61, "Munge Dweevil", "GasOtakara" },
	{ 62, "Anode Dweevil", "ElecOtakara" },
	{ 63, "Hermit Crawmad", "Jigumo" },
	{ 64, "Hermit Crawmad Nest", "JigumoNest" },
	{ 65, "Ravenous Whiskerpillar", "Imomushi" },
	{ 66, "Man-at-Legs", "Houdai" },
	{ 67, "Bulbmin", "LeafChappy" },
	{ 68, "Mitite", "TamagoMushi" },
	{ 69, "Raging Long Legs", "BigFoot" },
	{ 70, "Pileated Snagret", "SnakeWhole" },
	{ 71, "Ranging Bloyster", "UmiMushi" },
	{ 72, "Greater Spotted Jellyfloat", "OniKurage" },
	{ 73, "Titan Dweevil", "BigTreasure" },
	{ 74, "Rock (projectile)", "Stone" },
	{ 75, "Armored Cannon Beetle Larva", "Kabuto" },
	{ 76, "Dwarf Bulbear", "KumaKochappy" },
	{ 77, "Unmarked Spectralids", "ShijimiChou" },
	{ 78, "Gatling Groink", "MiniHoudai" },
	{ 79, "Skitter Leaf", "Sokkuri" },
	{ 80, "Horsetail", "Tukushi" },
	{ 81, "Seeding Dandelion", "Watage" },
	{ 82, "Candypop Bud base (crashes)", "Pom" },
	{ 83, "Breadbug Nest", "PanHouse" },
	{ 84, "Creeping Chrysanthemum", "Hana" },
	{ 85, "Glowstem (red)", "DaiodoRed" },
	{ 86, "Glowstem (green)", "DaiodoGreen" },
	{ 87, "Margaret", "Magaret" },
	{ 88, "Foxtail", "Nekojarashi" },
	{ 89, "Chigoyami paper", "Chiyogami" },
	{ 90, "Fiddlehead", "Zenmai" },
	{ 91, "Figwort (brown small)", "KareOoinu_s" },
	{ 92, "Figwort (brown large)", "KareOoinu_l" },
	{ 93, "Volatile Dweevil", "BombOtakara" },
	{ 94, "Segmented Crawbster", "DangoMushi" },
	{ 95, "Decorated Cannon Beetle", "Rkabuto" },
	{ 96, "Armored Cannon Beetle Larva (burrowed)", "Fkabuto" },
	{ 97, "Gatling Groink (pedestal)", "FminiHoudai" },
	{ 98, "Waterwraith rollers", "Tyre" },
	{ 99, "Waterwraith", "BlackMan" },
	{ 100, "Bloyster base (crashes)", "UmiMushiBase" },
	{ 101, "Toady Bloyster", "UmiMushiBlind" },
};
int findEnemy(const char* text)
{
	const NamedId* e = find(kEnemies, COUNT(kEnemies), text);
	return e ? e->mId : -1;
}
const char* enemyName(int id) { return nameOf(kEnemies, COUNT(kEnemies), id); }
