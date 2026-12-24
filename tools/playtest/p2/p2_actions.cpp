// Commands that act on the running game at once, and the object finder.
#include "p2_common.h"

#include <sys/stat.h>

#include "Dolphin/pad.h"
#include "Game/AIConstants.h"
#include "Game/Cave/Info.h"
#include "Game/Entities/BlackMan.h"
#include "Game/Entities/ItemBarrel.h"
#include "Game/Entities/ItemBigFountain.h"
#include "Game/Entities/ItemBridge.h"
#include "Game/Entities/ItemCave.h"
#include "Game/Entities/ItemDengekiGate.h"
#include "Game/Entities/ItemDownFloor.h"
#include "Game/Entities/ItemGate.h"
#include "Game/Entities/ItemHole.h"
#include "Game/Entities/ItemHoney.h"
#include "Game/Entities/ItemOnyon.h"
#include "Game/Entities/ItemPikihead.h"
#include "Game/Entities/ItemPlant.h"
#include "Game/Entities/ItemRock.h"
#include "Game/Entities/PelletItem.h"
#include "Game/Entities/PelletOtakara.h"
#include "Game/GameSystem.h"
#include "Game/Interaction.h"
#include "Game/MapMgr.h"
#include "Game/MoviePlayer.h"
#include "Game/Navi.h"
#include "Game/NaviState.h"
#include "Game/PelletList.h"
#include "Game/PikiMgr.h"
#include "Game/PikiState.h"
#include "Game/SingleGame.h"
#include "Game/SingleGameSection.h"
#include "Game/TimeMgr.h"
#include "Game/VsGame.h"
#include "Game/VsGameSection.h"
#include "Game/gamePlayData.h"
#include "Game/gameStages.h"
#include "Game/gameStat.h"
#include "Game/generalEnemyMgr.h"
#include "Game/mapParts.h"
#include "Game/pelletMgr.h"
#include "Iterator.h"
#include "JSystem/JStudio/TControl.h"
#include "PikiAI.h"
#include "Screen/Game2DMgr.h"
#include "System.h"
#include "og/Screen/DispMember.h"

#include "settings/pc_settings.h"

using namespace Game;

// ------------------------------------------------------------------------ squad

float groundY(float x, float z)
{
	Vector3f pos(x, 0.0f, z);
	return mapMgr ? mapMgr->getMinY(pos) : 0.0f;
}

// Places on a spiral around the captain, without the game's random numbers.
static Vector3f spiral(const Vector3f& centre, int index)
{
	const float angle = 2.399963f * index;
	const float dist  = 22.0f + 5.0f * sqrtf((float)index);
	Vector3f pos(centre.x + dist * sinf(angle), centre.y, centre.z + dist * cosf(angle));
	const float y = groundY(pos.x, pos.z);
	// Next to a wall or a ledge the spiral can leave the captain's level.
	if (fabsf(y - centre.y) > 40.0f) return centre;
	pos.y = y;
	return pos;
}

static void follow(Piki* piki, Navi* navi)
{
	piki->mNavi = navi;
	PikiAI::ActFormationInitArg arg(navi);
	piki->mBrain->start(PikiAI::ACT_Formation, &arg);
}

static bool inSquadOf(Piki* piki, Navi* navi)
{
	return piki->isAlive() && piki->mNavi == navi && piki->getCurrActionID() == PikiAI::ACT_Formation;
}

int spawnSquad(const Where& at, const SquadSpec& squad)
{
	Navi* navi = activeNavi(at);
	if (!navi) return 0;
	const Vector3f centre = navi->getPosition();
	int born              = 0;
	for (int kind = 0; kind < PikiColorCount; kind++) {
		for (int happa = 0; happa < PikiGrowthStageCount; happa++) {
			for (int i = 0; i < squad.mCount[kind][happa]; i++) {
				Piki* piki = pikiMgr->birth();
				if (!piki) return born; // the field limit
				piki->init(nullptr);
				piki->changeShape(kind);
				piki->changeHappa(happa);
				Vector3f pos = spiral(centre, born++);
				piki->setPosition(pos, false);
				follow(piki, navi);
			}
			if (squad.mCount[kind][happa] && at.mSingle && kind < StoredPikiCount) playData->setMeetPikmin(kind);
		}
	}
	return born;
}

int callSquad(const Where& at)
{
	Navi* navi = activeNavi(at);
	if (!navi) return 0;
	const Vector3f centre = navi->getPosition();
	int count             = 0;
	Iterator<Piki> it(pikiMgr);
	CI_LOOP(it)
	{
		Piki* piki = *it;
		if (!piki->isAlive() || piki->isZikatu() || (piki->getKind() == Bulbmin && !piki->isPikmin())) continue;
		piki->endStick();
		piki->mFsm->transitForce(piki, PIKISTATE_Walk, nullptr);
		Vector3f pos = spiral(centre, count++);
		piki->setPosition(pos, false);
		follow(piki, navi);
	}
	return count;
}

static int dismissSquad(const Where& at)
{
	Navi* navi = activeNavi(at);
	int gone   = 0;
	Iterator<Piki> it(pikiMgr);
	CI_LOOP(it)
	{
		Piki* piki = *it;
		if (!inSquadOf(piki, navi)) continue;
		if (at.mSingle && at.mState == SingleGame::SGS_Game && piki->getKind() < StoredPikiCount)
			playData->mPikiContainer.getCount(piki->getKind(), piki->getHappa())++;
		PikiKillArg arg(CKILL_DontCountAsDeath | CKILL_Unk17);
		piki->kill(&arg);
		gone++;
	}
	return gone;
}

void moveCaptain(const Where& at, float x, float z, bool withSquad)
{
	Navi* navi = activeNavi(at);
	if (!navi) return;
	Vector3f pos(x, 0.0f, z);
	pos.y = groundY(x, z);
	navi->setPosition(pos, false);
	Vector3f still(0.0f);
	navi->setVelocity(still);
	if (!withSquad) return;
	int index = 0;
	Iterator<Piki> it(pikiMgr);
	CI_LOOP(it)
	{
		Piki* piki = *it;
		if (!inSquadOf(piki, navi)) continue;
		Vector3f spot = spiral(pos, index++);
		piki->setPosition(spot, false);
	}
}

// --------------------------------------------------------------- object finder

// The game keeps plants with its enemies. The ids are those of p2_names.cpp.
static bool isPlant(int id) { return id == 0 || (id >= 46 && id <= 52) || id == 80 || id == 81 || (id >= 85 && id <= 92); }

struct Thing {
	Creature* mCreature;
	const char* mClass;
	char mName[48];
	int mId; // enemy id, pellet index, or -1
	Vector3f mPos;
	float mDist;
	float mHp;    // negative: has none
	float mHpMax; // negative: unknown
	int mState;
	int mPikmin; // carriers or workers, -1 when it does not apply
	bool mAlive;
	char mExtra[64];
};

struct ThingList {
	enum { kMax = 400 };
	Thing mItem[kMax];
	int mCount;
};
static ThingList sThings;

static Thing* addThing(Creature* creature, const char* cls, const char* name)
{
	if (!creature || sThings.mCount >= ThingList::kMax) return nullptr;
	Thing* t = &sThings.mItem[sThings.mCount++];
	memset((void*)t, 0, sizeof(*t));
	t->mCreature = creature;
	t->mClass    = cls;
	snprintf(t->mName, sizeof(t->mName), "%s", name ? name : cls);
	t->mId     = -1;
	t->mHp     = -1.0f;
	t->mHpMax  = -1.0f;
	t->mState  = -1;
	t->mPikmin = -1;
	t->mPos    = creature->getPosition();
	t->mAlive  = creature->isAlive();
	return t;
}

template <typename Mgr>
static void addItems(Mgr* mgr, const char* cls)
{
	if (!mgr) return;
	Iterator<BaseItem> it(mgr);
	CI_LOOP(it) { addThing(*it, cls, nullptr); }
}

static void addGates(NodeObjectMgr<ItemGate>& nodes, const char* cls)
{
	Iterator<ItemGate> it(&nodes);
	CI_LOOP(it)
	{
		ItemGate* gate = *it;
		if (Thing* t = addThing(gate, cls, nullptr)) {
			t->mHp    = gate->mCurrentSegmentHealth;
			t->mHpMax = gate->mMaxSegmentHealth;
			t->mState = gate->getStateID();
			snprintf(t->mExtra, sizeof(t->mExtra), "segments_down %d of %d", gate->mSegmentsDown, gate->mMaxSegments);
		}
	}
}

static const char* pelletClass(int kind)
{
	switch (kind) {
	case PelletType::Number: return "pellet";
	case PelletType::Carcass: return "carcass";
	case PelletType::Berry: return "berry";
	case PelletType::Treasure: return "treasure";
	case PelletType::Upgrade: return "kit_item";
	}
	return "pellet";
}

static void collectThings(const Where& at)
{
	sThings.mCount = 0;
	if (generalEnemyMgr) {
		GeneralMgrIterator<EnemyBase> it(generalEnemyMgr);
		CI_LOOP(it)
		{
			EnemyBase* enemy = it.getObject();
			const int id     = enemy->getEnemyTypeID();
			if (Thing* t = addThing(enemy, isPlant(id) ? "plant" : "enemy", enemyName(id))) {
				t->mId     = id;
				t->mHp     = enemy->mHealth;
				t->mHpMax  = enemy->mMaxHealth;
				t->mState  = enemy->mCurrentLifecycleState ? enemy->getStateID() : -1;
				t->mPikmin = enemy->mStuckPikminCount;
				if (id == EnemyTypeID::EnemyID_BlackMan)
					snprintf(t->mExtra, sizeof(t->mExtra), "timer %.1f", static_cast<BlackMan::Obj*>(enemy)->getTimer());
			}
		}
	}
	if (pelletMgr) {
		PelletIterator it;
		CI_LOOP(it)
		{
			Pellet* pellet = *it;
			if (!pellet->isAlive() || !pellet->mConfig) continue;
			if (Thing* t = addThing(pellet, pelletClass(pellet->getKind()), pellet->mConfig->mParams.mName.mData)) {
				t->mId     = pellet->mConfig->mParams.mIndex;
				t->mState  = pellet->mCurrentState ? pellet->getStateID() : -1;
				t->mPikmin = pellet->getTotalPikmins();
				snprintf(t->mExtra, sizeof(t->mExtra), "carry %d to %d%s%s", (int)pellet->mConfig->mParams.mMin.mData,
				         (int)pellet->mConfig->mParams.mMax.mData, pellet->mCaptureMatrix ? ", inside an enemy" : "",
				         pellet->getBuryDepth() > 0.0f ? ", buried" : "");
			}
		}
	}
	if (itemGateMgr) addGates(itemGateMgr->mNodeObjectMgr, "gate");
	if (ItemDengekiGate::mgr) addGates(ItemDengekiGate::mgr->mNodeObjectMgr, "electric_gate");
	addItems(ItemCave::mgr, "cave");
	addItems(ItemHole::mgr, "hole");
	addItems(ItemBigFountain::mgr, "geyser");
	addItems(ItemBarrel::mgr, "clog");
	addItems(ItemBridge::mgr, "bridge");
	addItems(ItemDownFloor::mgr, "bag");
	addItems(ItemPlant::mgr, "burgeoning_spiderwort");
	addItems(ItemRock::mgr, "rock");
	if (ItemOnyon::mgr) {
		Iterator<Onyon> it(ItemOnyon::mgr);
		CI_LOOP(it)
		{
			Onyon* onyon     = *it;
			const bool ship  = onyon->mOnyonType == ONYON_TYPE_SHIP;
			const bool pod   = onyon->mOnyonType == ONYON_TYPE_POD;
			const char* name = ship ? "ship" : pod ? "pod" : colourName(onyon->mOnyonType);
			if (Thing* t = addThing(onyon, ship ? "ship" : pod ? "pod" : "onion", name)) t->mId = onyon->mOnyonType;
		}
	}
	if (ItemPikihead::mgr) {
		Iterator<ItemPikihead::Item> it(ItemPikihead::mgr);
		CI_LOOP(it)
		{
			ItemPikihead::Item* head = *it;
			if (Thing* t = addThing(head, "sprout", colourName(head->mColor))) t->mState = head->getStateID();
		}
	}
	for (int i = 0; i < sThings.mCount; i++) {
		Thing& t = sThings.mItem[i];
		if (strcmp(t.mClass, "cave") == 0) {
			ItemCave::Item* cave = static_cast<ItemCave::Item*>(t.mCreature);
			const u32 id         = cave->mCaveID.getID();
			char text[5];
			snprintf(t.mName, sizeof(t.mName), "%s", caveName(id) ? caveName(id) : caveIdText(id, text));
			if (cave->mBarrel) snprintf(t.mExtra, sizeof(t.mExtra), "clogged");
		} else if (strcmp(t.mClass, "hole") == 0) {
			ItemHole::Item* hole = static_cast<ItemHole::Item*>(t.mCreature);
			snprintf(t.mExtra, sizeof(t.mExtra), "%s", hole->canRide() ? "open" : hole->mBarrel ? "clogged" : "closed");
		} else if (strcmp(t.mClass, "geyser") == 0) {
			ItemBigFountain::Item* geyser = static_cast<ItemBigFountain::Item*>(t.mCreature);
			t.mState                      = geyser->getStateID();
			snprintf(t.mExtra, sizeof(t.mExtra), "%s", t.mState == ItemBigFountain::BIGFOUNTAIN_Out ? "open" : "not open");
		}
	}
	Navi* navi = activeNavi(at);
	if (!navi) return;
	const Vector3f centre = navi->getPosition();
	for (int i = 0; i < sThings.mCount; i++) {
		const float dx = sThings.mItem[i].mPos.x - centre.x, dz = sThings.mItem[i].mPos.z - centre.z;
		sThings.mItem[i].mDist = sqrtf(dx * dx + dz * dz);
	}
	// Few hundred entries, insertion sort by distance.
	for (int i = 1; i < sThings.mCount; i++) {
		const Thing key = sThings.mItem[i];
		int j           = i - 1;
		for (; j >= 0 && sThings.mItem[j].mDist > key.mDist; j--) sThings.mItem[j + 1] = sThings.mItem[j];
		sThings.mItem[j + 1] = key;
	}
}

static bool wanted(const Thing& t, const char* what)
{
	if (!what || strcasecmp(what, "all") == 0) return true;
	if (sameName(t.mClass, what) || sameName(t.mName, what)) return true;
	if (sameName(what, "item")) return strcmp(t.mClass, "enemy") != 0;
	if (strcmp(t.mClass, "enemy") == 0 || strcmp(t.mClass, "plant") == 0) return t.mId == findEnemy(what);
	if (strcmp(t.mClass, "cave") == 0) return caveName(findCave(what)) && sameName(caveName(findCave(what)), t.mName);
	if (strcmp(t.mClass, "onion") == 0) return t.mId == findColour(what);
	return false;
}

// The words after the command form the name: near dwarf red bulborb.
static const char* joinWords(const Args& args, int first, char* out, size_t cap, int* nth)
{
	size_t used = 0;
	out[0]      = 0;
	*nth        = 1;
	for (int i = first; i < args.mCount; i++) {
		if (strchr(args.mWord[i], '=')) continue;
		if (args.mWord[i][0] == '#') {
			*nth = atoi(args.mWord[i] + 1);
			continue;
		}
		used += snprintf(out + used, cap - used, "%s%s", used ? " " : "", args.mWord[i]);
		if (used >= cap) break;
	}
	return out[0] ? out : nullptr;
}

static Thing* pick(const Where& at, const char* what, int nth)
{
	collectThings(at);
	for (int i = 0; i < sThings.mCount; i++)
		if (wanted(sThings.mItem[i], what) && --nth <= 0) return &sThings.mItem[i];
	return nullptr;
}

static void thingJson(Json& json, const char* key, const Thing& t)
{
	json.open(key, '{');
	json.str("class", t.mClass);
	json.str("name", t.mName);
	if (t.mId >= 0) json.integer("id", t.mId);
	json.num("x", t.mPos.x);
	json.num("y", t.mPos.y);
	json.num("z", t.mPos.z);
	json.num("dist", t.mDist);
	if (t.mHp >= 0.0f || t.mHpMax >= 0.0f) {
		json.num("hp", t.mHp);
		json.num("hp_max", t.mHpMax);
	}
	if (t.mState >= 0) json.integer("state", t.mState);
	if (t.mPikmin >= 0) json.integer("pikmin", t.mPikmin);
	json.boolean("alive", t.mAlive);
	if (t.mExtra[0]) json.str("note", t.mExtra);
	json.close('}');
}

// --------------------------------------------------------------------- watching

static Creature* sWatched = nullptr;
static char sWatchClass[24];

void watchTelemetry(Json& json, const Where& at)
{
	if (!sWatched) {
		json.null("watch");
		return;
	}
	// The object may be gone. It is only read when it is still in a live list.
	if (at.mWorld && activeNavi(at)) {
		collectThings(at);
		for (int i = 0; i < sThings.mCount; i++) {
			if (sThings.mItem[i].mCreature == sWatched && strcmp(sThings.mItem[i].mClass, sWatchClass) == 0) {
				thingJson(json, "watch", sThings.mItem[i]);
				return;
			}
		}
	}
	json.open("watch", '{');
	json.str("class", sWatchClass);
	json.boolean("alive", false);
	json.str("note", "gone");
	json.close('}');
}

// -------------------------------------------------------------------- the rest

// A free spot beside something: the direction with the flattest ground.
static Vector3f spotBeside(const Vector3f& pos, float dist, const Vector3f& from)
{
	Vector3f best(pos.x + dist, pos.y, pos.z);
	float bestScore  = 1e9f;
	const float base = groundY(pos.x, pos.z);
	const float toMe = atan2f(from.x - pos.x, from.z - pos.z);
	for (int i = 0; i < 16; i++) {
		const float angle = toMe + 6.2831853f * i / 16.0f;
		const float x = pos.x + dist * sinf(angle), z = pos.z + dist * cosf(angle);
		const float y = groundY(x, z);
		float turn    = (i <= 8 ? i : 16 - i) * 0.5f; // prefer the side the captain is on
		float score   = fabsf(y - base) + turn;
		if (score < bestScore) {
			bestScore = score;
			best      = Vector3f(x, y, z);
		}
	}
	return best;
}

static int spawnEnemy(const Where& at, const Args& args, Reply& reply)
{
	char text[96];
	int count;
	const char* what = joinWords(args, 1, text, sizeof(text), &count);
	const int id     = findEnemy(what);
	if (id < 0) return reply.error("no enemy named %s", what ? what : "?");
	Navi* navi        = activeNavi(at);
	const int poolId  = EnemyInfoFunc::getEnemyInfo(id, 0xFFFF) ? EnemyNumInfo::getOriginalEnemyID(id) : id;
	EnemyMgrBase* mgr = generalEnemyMgr->getEnemyMgr(poolId);
	if (!mgr || mgr->mNumObjects >= mgr->mObjLimit) {
		// Which kinds this map has loaded, with a free place in their pool.
		size_t used = 0;
		char free[600];
		free[0] = 0;
		for (EnemyMgrNode* node = static_cast<EnemyMgrNode*>(generalEnemyMgr->mEnemyMgrNode.mChild); node && used < sizeof(free);
		     node               = static_cast<EnemyMgrNode*>(node->mNext)) {
			EnemyMgrBase* pool = generalEnemyMgr->getEnemyMgr(node->mEnemyID);
			if (pool && pool->mNumObjects < pool->mObjLimit)
				used += snprintf(free + used, sizeof(free) - used, "%s%s", used ? ", " : "", enemyName(node->mEnemyID));
		}
		return reply.error("%s: %s. Free on this map: %s", enemyName(id), mgr ? "all of this map are alive already" : "not loaded on this map",
		                   free[0] ? free : "none");
	}
	EnemyBirthArg arg;
	const float dist = args.get("dist") ? strtof(args.get("dist"), nullptr) : 150.0f;
	arg.mPosition    = spotBeside(navi->getPosition(), dist, navi->getPosition());
	arg.mFaceDir     = navi->getFaceDir();
	EnemyBase* enemy = generalEnemyMgr->birth(id, arg);
	if (!enemy) return reply.error("the enemy pool gave none");
	enemy->init(nullptr);
	return reply.ok("%s at %.0f, %.0f", enemyName(id), arg.mPosition.x, arg.mPosition.z);
}

static int spawnThing(const Where& at, const Args& args, Reply& reply)
{
	Navi* navi = activeNavi(at);
	if (args.word(1) && strcasecmp(args.word(1), "pellet") == 0) { // spawn pellet red 5
		const int colour = findColour(args.word(2));
		const int size   = args.word(3) ? atoi(args.word(3)) : 1;
		if (colour < 0 || colour > Yellow) return reply.error("spawn pellet <red|yellow|blue> <1|5|10|20>");
		PelletNumberInitArg arg(size, colour);
		Pellet* pellet = pelletMgr->birth(&arg);
		if (!pellet) return reply.error("no free pellet");
		Vector3f pos = spotBeside(navi->getPosition(), 60.0f, navi->getPosition());
		pellet->setPosition(pos, false);
		return reply.ok("%s %d pellet at %.0f, %.0f", colourName(colour), size, pos.x, pos.z);
	}
	if (args.word(1) && strcasecmp(args.word(1), "treasure") == 0) { // spawn treasure <config name>
		const char* name     = args.word(2);
		BasePelletMgr* mgr   = PelletOtakara::mgr;
		PelletConfig* config = name && mgr ? mgr->mConfigList->getPelletConfig(const_cast<char*>(name)) : nullptr;
		if (!config && name && PelletItem::mgr) {
			mgr    = PelletItem::mgr;
			config = mgr->mConfigList->getPelletConfig(const_cast<char*>(name));
		}
		if (!config) return reply.error("no treasure named %s. find treasure lists the names on this map", name ? name : "?");
		if (!mgr->used(config->mParams.mIndex)) return reply.error("the model of %s is not loaded on this map", name);
		PelletInitArg arg;
		arg.mTextIdentifier     = config->mParams.mName.mData;
		arg.mPelletType         = mgr->getMgrID();
		arg.mPelletIndex        = config->mParams.mIndex;
		arg.mDontCheckCollected = 1;
		Pellet* pellet          = pelletMgr->birth(&arg);
		if (!pellet) return reply.error("no free slot for a treasure");
		Vector3f pos = spotBeside(navi->getPosition(), 80.0f, navi->getPosition());
		pellet->setPosition(pos, false);
		return reply.ok("%s at %.0f, %.0f", name, pos.x, pos.z);
	}
	return spawnEnemy(at, args, reply);
}

static int hurtThing(const Where& at, Thing* t, float damage, Reply& reply)
{
	Navi* navi = activeNavi(at);
	if (strcmp(t->mClass, "enemy") == 0 || strcmp(t->mClass, "plant") == 0) {
		EnemyBase* enemy = static_cast<EnemyBase*>(t->mCreature);
		if (damage < 0.0f) damage = enemy->mHealth + 1.0f;
		enemy->addDamage(damage, 1.0f);
		return reply.ok("%.0f damage to %s, it had %.0f", damage, t->mName, t->mHp);
	}
	if (damage < 0.0f) damage = 100000.0f;
	InteractAttack attack(navi, damage, nullptr);
	t->mCreature->stimulate(attack);
	return reply.ok("%.0f damage to %s", damage, t->mName);
}

static int unlock(const Where& at, const char* what, Reply& reply)
{
	if (!playData || !at.mSingle || at.mState < 0) return reply.error("story mode only");
	const bool all = strcasecmp(what, "all") == 0;
	bool known     = all;
	if (all || strcasecmp(what, "areas") == 0) {
		known = true;
		for (int i = 0; i < MAX_LEVELS; i++)
			if (!playData->courseOpen(i)) playData->openCourse(i);
		playData->mOlimarData[0].getItem(OlimarData::ODII_SphericalAtlas);
		playData->mOlimarData[0].getItem(OlimarData::ODII_GeographicProjection);
	}
	if (all || strcasecmp(what, "onions") == 0) {
		known = true;
		for (int kind = 0; kind < StoredPikiCount; kind++) {
			playData->setContainer(kind);
			playData->setMeetPikmin(kind);
			if (kind <= LastOnyon) playData->setBootContainer(kind);
			// An Onion with nobody left plays the extinction scene.
			if (playData->mPikiContainer.getColorSum(kind) == 0) playData->mPikiContainer.getCount(kind, Leaf) = 50;
		}
	}
	if (all || strcasecmp(what, "sprays") == 0) {
		known = true;
		playData->setDemoFlag(DEMO_First_Spicy_Berry);
		playData->setDemoFlag(DEMO_First_Bitter_Berry);
		playData->setDemoFlag(DEMO_First_Spicy_Spray_Made);
		playData->setDemoFlag(DEMO_First_Bitter_Spray_Made);
		for (int i = 0; i < 2; i++)
			if (playData->mSprayCount[i] < 10) playData->mSprayCount[i] = 10;
	}
	if (all || strcasecmp(what, "kit") == 0) {
		known = true;
		for (int i = 0; i < OlimarData::ODII_FIRST_NON_EXPLORATION_KIT_ITEM; i++) playData->mOlimarData[0].getItem(i);
	}
	if (all || strcasecmp(what, "captains") == 0) {
		known = true;
		playData->setDemoFlag(DEMO_Unlock_Captain_Switch);
		playData->setDemoFlag(DEMO_First_Use_Louie);
		playData->setDemoFlag(DEMO_Reunite_Captains);
	}
	if (all || strcasecmp(what, "cutscenes") == 0) {
		known = true;
		for (int i = 0; i < DEMO_COUNT; i++) playData->setDemoFlag(i);
	}
	if (all || strcasecmp(what, "piklopedia") == 0) {
		known = true;
		for (int i = 0; i < playData->mTekiStatMgr.mCount; i++) {
			TekiStat::Info* info = playData->mTekiStatMgr.getTekiInfo(i);
			if (info->mKilledTekiCount == 0) info->mKilledTekiCount = 1;
			info->mState.set(TEKISTAT_STATE_UPDATED | TEKISTAT_STATE_OUT_OF_DATE);
		}
	}
	// Not part of "all": every treasure found ends the game at the next landing.
	if (strcasecmp(what, "treasures") == 0) {
		known = true;
		KindCounter* lists[2] = { &playData->mZukanStat->mOtakara, &playData->mZukanStat->mItem };
		for (KindCounter* list : lists)
			for (int i = 0; i < list->getNumKinds(); i++) (*list)(i) |= KindCounter::KCF_Earned | KindCounter::KCF_IsOld;
		playData->setStoryFlag(STORY_AllTreasuresCollected);
	}
	if (!known) return reply.error("unlock areas|onions|sprays|kit|captains|cutscenes|piklopedia|treasures|all");
	return reply.ok("unlocked %s in the running game; it reaches the scratch save at the next save", what);
}

static int setValue(const Where& at, const Args& args, Reply& reply)
{
	const char* what = args.word(1);
	float value      = 0.0f;
	if (!what || !args.number(args.mCount - 1, &value)) return reply.error("set day|pokos|spicy|bitter|stored <colour> <n>");
	if (!at.mSingle && !at.mVs) return reply.error("no game is running");
	if (at.mState < 0 || !playData) return reply.retry("the game is still loading");
	if (strcasecmp(what, "day") == 0) {
		if (value < 1) return reply.error("day must be 1 or more");
		gameSystem->mTimeMgr->mDayCount = (u32)value - 1;
	} else if (strcasecmp(what, "pokos") == 0) {
		playData->mPokoCount = (int)value;
	} else if (strcasecmp(what, "spicy") == 0) {
		playData->mSprayCount[0] = (int)value;
	} else if (strcasecmp(what, "bitter") == 0) {
		playData->mSprayCount[1] = (int)value;
	} else if (strcasecmp(what, "stored") == 0) {
		const int kind = findColour(args.word(2));
		if (kind < 0 || kind >= StoredPikiCount) return reply.error("set stored <red|yellow|blue|purple|white> <n>");
		for (int happa = 0; happa < PikiGrowthStageCount; happa++) playData->mPikiContainer.getCount(kind, happa) = 0;
		playData->mPikiContainer.getCount(kind, Leaf) = (int)value;
	} else {
		return reply.error("cannot set %s", what);
	}
	return reply.ok("%s is %g", what, value);
}

int setPiklopedia(const char* list, bool apply, char* why, size_t cap)
{
	TekiStat::Mgr& stats = playData->mTekiStatMgr;
	if (apply)
		for (int i = 0; i < stats.mCount; i++) stats.getTekiInfo(i)->mState.clear();
	int count = 0;
	char name[64];
	for (const char* at = list; *at;) {
		const size_t len = strcspn(at, ",");
		snprintf(name, sizeof(name), "%.*s", (int)len, at);
		at += len + (at[len] ? 1 : 0);
		const int id = findEnemy(name);
		if (id < 0) {
			snprintf(why, cap, "no creature named %s", name);
			return -1;
		}
		count++;
		if (!apply) continue;
		TekiStat::Info* info = stats.getTekiInfo(id);
		if (info->mKilledTekiCount == 0) info->mKilledTekiCount = 1;
		info->mState.set(TEKISTAT_STATE_UPDATED | TEKISTAT_STATE_OUT_OF_DATE);
	}
	return count;
}

// A valid captain of the model maker: a coloured box on three of Olimar's joints.
// Settings p2Captain1Id and p2Captain2Id choose it on the Captains screen, which
// reads the folder each time it opens. The working directory is the run's own.
static int writePack(const Args& args, Reply& reply)
{
	const char* name = args.word(1);
	unsigned rgb     = 0;
	if (!name || !args.word(2) || sscanf(args.word(2), "%6x", &rgb) != 1 || strpbrk(name, "/.")) return reply.error("pack <folder name> <RRGGBB>");
	static const char* const kBones[] = { "sebonjnt", "headjnt", "kosinull" };
	static const float kFaces[6][5][3] = {
		{ { 1, 0, 0 }, { 1, -1, -1 }, { 1, 1, -1 }, { 1, 1, 1 }, { 1, -1, 1 } },
		{ { -1, 0, 0 }, { -1, -1, 1 }, { -1, 1, 1 }, { -1, 1, -1 }, { -1, -1, -1 } },
		{ { 0, 1, 0 }, { -1, 1, -1 }, { -1, 1, 1 }, { 1, 1, 1 }, { 1, 1, -1 } },
		{ { 0, -1, 0 }, { -1, -1, 1 }, { -1, -1, -1 }, { 1, -1, -1 }, { 1, -1, 1 } },
		{ { 0, 0, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 }, { -1, -1, 1 } },
		{ { 0, 0, -1 }, { -1, -1, -1 }, { -1, 1, -1 }, { 1, 1, -1 }, { 1, -1, -1 } },
	};
	char path[256];
	mkdir("Load", 0755);
	mkdir("Load/Characters", 0755);
	snprintf(path, sizeof(path), "Load/Characters/%s", name);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "Load/Characters/%s/model.nhm", name);
	FILE* model = fopen(path, "wb");
	if (!model) return reply.error("cannot write %s", path);
	const u32 kBoneCount = sizeof(kBones) / sizeof(kBones[0]);
	const u32 head[3]    = { 1, kBoneCount, 1 };
	fwrite("NHM1", 1, 4, model);
	fwrite(head, 4, 3, model);
	for (const char* bone : kBones) {
		const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
		fputc((int)strlen(bone), model);
		fputs(bone, model);
		fwrite(identity, 4, 16, model);
	}
	const u32 mesh[4] = { kBoneCount * 6 * 6, 4, 4, 64 }; // vertices, texture size, texture bytes
	fwrite(mesh, 4, 4, model);
	for (u8 bone = 0; bone < kBoneCount; bone++)
		for (const auto& face : kFaces)
			for (int corner : { 0, 1, 2, 0, 2, 3 }) {
				const float* p       = face[corner + 1];
				const float vertex[8] = { p[0] * 2.5f, p[1] * 2.5f, p[2] * 2.5f, face[0][0], face[0][1], face[0][2], 0.5f, 0.5f };
				const u8 bones[4]     = { bone, 0, 0, 0 };
				const float weight[4] = { 1, 0, 0, 0 };
				fwrite(vertex, 4, 8, model);
				fwrite(bones, 1, 4, model);
				fwrite(weight, 4, 4, model);
			}
	const u8 texel[4] = { u8(rgb >> 16), u8(rgb >> 8), u8(rgb), 255 };
	for (int i = 0; i < 16; i++) fwrite(texel, 1, 4, model);
	fclose(model);
	snprintf(path, sizeof(path), "Load/Characters/%s/character.json", name);
	FILE* info = fopen(path, "w");
	if (!info) return reply.error("cannot write %s", path);
	fprintf(info, "{\"format\": 2, \"name\": \"%s\", \"author\": \"test\", \"target\": \"captain\", \"skeleton\": \"olimar\"}\n", name);
	fclose(info);
	return reply.ok("captain %s written", name);
}

static int openPause(const Where& at, Reply& reply)
{
	if (!at.mWorld || !hasControl(at)) return reply.retry("the captain is not free to pause yet");
	if (!at.mSingle) return reply.error("press Start for the pause menu of battles");
	og::Screen::DispMemberSMenuAll disp;
	at.mSingle->setDispMemberSMenu(disp);
	if (!Screen::gGame2DMgr->open_SMenu(disp)) return reply.retry("the pause menu does not open right now");
	gameSystem->setPause(true, "open-sm", 3);
	gameSystem->setMoviePause(true, "open-sm");
	return reply.ok("pause menu, press L or R for its other pages");
}

static int openScreen(const Where& at, const Args& args, Reply& reply)
{
	static const char kUsage[] = "open pause|onion <colour>|ship|cave [name]|hole|geyser";
	const char* what           = args.word(1);
	if (!what) return reply.error("%s", kUsage);
	if (strcasecmp(what, "pause") == 0) return openPause(at, reply);
	if (!at.mSingle || !hasControl(at)) return reply.retry("the captain is not free yet");
	SingleGameSection* game = at.mSingle;
	Navi* navi              = activeNavi(at);

	if (strcasecmp(what, "onion") == 0 || strcasecmp(what, "ship") == 0) {
		if (gameSystem->mTimeMgr->mDayCount == 0) return reply.error("the Onions stay closed on day 1");
		Onyon* onyon = nullptr;
		if (ItemOnyon::mgr)
			onyon = strcasecmp(what, "ship") == 0 ? ItemOnyon::mgr->mUfo : ItemOnyon::mgr->getOnyon(findColour(args.word(2) ? args.word(2) : "red"));
		if (!onyon) return reply.error("no such Onion here");
		Vector3f pos = onyon->getPosition();
		moveCaptain(at, pos.x, pos.z, false);
		NaviContainerArg arg(onyon);
		navi->mFsm->transit(navi, NSID_Container, &arg);
		return reply.ok("%s menu", what);
	}

	const char* cls = nullptr;
	for (const char* name : { "cave", "hole", "geyser" })
		if (strcasecmp(what, name) == 0) cls = name;
	if (!cls) return reply.error("%s", kUsage);
	char text[96];
	int nth;
	const char* name = joinWords(args, 2, text, sizeof(text), &nth);
	Thing* t         = pick(at, name ? name : cls, nth);
	if (!t || strcmp(t->mClass, cls) != 0) return reply.error("no %s on this map", name ? name : what);
	Vector3f spot = spotBeside(t->mPos, 40.0f, navi->getPosition());
	moveCaptain(at, spot.x, spot.z, true);
	Creature* target = t->mCreature;
	// The prompt that A opens. It counts the squad and fills the save data.
	if (strcmp(cls, "cave") == 0) game->openCaveInMenu(static_cast<ItemCave::Item*>(target), navi->mNaviIndex);
	else if (strcmp(cls, "hole") == 0) game->openCaveMoreMenu(static_cast<ItemHole::Item*>(target), navi->mController1);
	else game->openKanketuMenu(static_cast<ItemBigFountain::Item*>(target), navi->mController1);
	return reply.ok("prompt of the %s, choose with the stick and A", what);
}

static int menuPress(const Args& args, Reply& reply)
{
	static const struct {
		const char* mName;
		unsigned short mButton;
	} kButtons[] = {
		{ "a", PAD_BUTTON_A },       { "b", PAD_BUTTON_B },         { "up", PAD_BUTTON_UP }, { "down", PAD_BUTTON_DOWN },
		{ "left", PAD_BUTTON_LEFT }, { "right", PAD_BUTTON_RIGHT }, { "l", PAD_TRIGGER_L },  { "r", PAD_TRIGGER_R },
	};
	for (const auto& button : kButtons) {
		if (!args.word(1) || strcasecmp(button.mName, args.word(1)) != 0) continue;
		pc_settings_touch_buttons(button.mButton);
		return reply.ok("%s in the menu that the port draws", button.mName);
	}
	if (args.word(1) && strcasecmp(args.word(1), "f1") == 0) {
		pc_settings_request_toggle();
		return reply.ok("F1 menu toggled");
	}
	return reply.error("menu a|b|up|down|left|right|l|r|f1");
}

const char* actionHelp()
{
	return "squad <colour> <n> [leaf|bud|flower]  or  squad red:40:flower,blue:20  # replaces the squad\n"
	       "squad add <...>  /  squad none  /  squad call  # call: everybody on the field joins\n"
	       "teleport <x> <z> [alone]\n"
	       "near <thing> [#n] [dist=60]  # captain and squad go beside it\n"
	       "find [thing] [n=8]  # JSON list, nearest first: enemy, treasure, kit_item, pellet, carcass, gate, electric_gate,\n"
	       "                    # cave, hole, geyser, clog, bridge, bag, onion, ship, pod, sprout, or a name\n"
	       "watch <thing> [#n]  /  watch off  # telemetry key watch\n"
	       "kill_nearest  /  kill <thing>  /  hurt <thing> <damage>\n"
	       "spawn <enemy> [dist=150]  /  spawn pellet <colour> <1|5|10|20>  /  spawn treasure <name>\n"
	       "collect  # the nearest treasure goes to the ship or the pod\n"
	       "waterwraith <seconds>  # when it falls\n"
	       "sun <0..1>  /  end_day  /  health <points>\n"
	       "set day|pokos|spicy|bitter <n>  /  set stored <colour> <n>\n"
	       "unlock areas|onions|sprays|kit|captains|cutscenes|piklopedia|treasures|all\n"
	       "open pause|onion <colour>|ship|cave [name]|hole|geyser\n"
	       "menu a|b|up|down|left|right|l|r|f1  # menus that the port draws\n"
	       "captain  # switch captain\n"
	       "pack <folder name> <RRGGBB>  # writes a custom captain into the run's own game folder\n"
	       "skip  # skip the running cutscene\n";
}

int runAction(const Args& args, Reply& reply, const Where& at)
{
	const char* cmd = args.word(0);
	char text[256];
	int nth = 1;

	if (strcasecmp(cmd, "menu") == 0) return menuPress(args, reply);
	if (strcasecmp(cmd, "pack") == 0) return writePack(args, reply);
	if (strcasecmp(cmd, "unlock") == 0) return unlock(at, args.word(1) ? args.word(1) : "", reply);
	if (strcasecmp(cmd, "set") == 0) return setValue(at, args, reply);
	if (strcasecmp(cmd, "skip") == 0) {
		if (!isMoviePlaying(nullptr)) return reply.error("no cutscene is running");
		if (moviePlayer->mDemoState != DEMOSTATE_Playing || !moviePlayer->mStudioControl) return reply.retry("the cutscene is loading or ending");
		if (moviePlayer->mStudioControl->mSuspend) return reply.retry("the cutscene waits for its text, press A");
		moviePlayer->skip();
		return reply.ok("skipped");
	}
	if (strcasecmp(cmd, "watch") == 0 && args.has("off")) {
		sWatched = nullptr;
		return reply.ok("watching nothing");
	}

	static const char* const kWorldCommands[]
	    = { "squad", "teleport", "near", "find", "watch", "kill_nearest", "kill", "hurt", "spawn", "collect", "waterwraith", "sun", "end_day", "health", "open", "captain" };
	bool known = false;
	for (const char* name : kWorldCommands) known = known || strcasecmp(cmd, name) == 0;
	if (!known) return reply.error("unknown command %s. help lists them", cmd);

	Navi* navi = activeNavi(at);
	if (!navi) return reply.retry("no stage or cave is running (scene %s)", sceneName(at));

	if (strcasecmp(cmd, "find") == 0) {
		const char* what = joinWords(args, 1, text, sizeof(text), &nth);
		const int limit  = args.getInt("n", 8);
		collectThings(at);
		Json json(reply.mOut, reply.mCap);
		json.raw("[");
		int shown = 0;
		for (int i = 0; i < sThings.mCount && shown < limit; i++) {
			if (!wanted(sThings.mItem[i], what)) continue;
			// Room for one more entry and the closing bracket.
			if (json.mLen + 320 > reply.mCap) break;
			thingJson(json, nullptr, sThings.mItem[i]);
			shown++;
		}
		json.raw("]");
		return PT_OK;
	}
	if (strcasecmp(cmd, "watch") == 0) {
		const char* what = joinWords(args, 1, text, sizeof(text), &nth);
		Thing* t         = pick(at, what, nth);
		if (!t) return reply.error("no %s on this map", what ? what : "object");
		sWatched = t->mCreature;
		snprintf(sWatchClass, sizeof(sWatchClass), "%s", t->mClass);
		return reply.ok("watching %s at %.0f, %.0f", t->mName, t->mPos.x, t->mPos.z);
	}

	// Everything below changes the world, so a cutscene must be over.
	if (isMoviePlaying(nullptr)) return reply.retry("a cutscene is running");

	if (strcasecmp(cmd, "teleport") == 0) {
		float x, z;
		if (!args.number(1, &x) || !args.number(2, &z)) return reply.error("teleport <x> <z> [alone]");
		moveCaptain(at, x, z, !args.has("alone"));
		const Vector3f pos = navi->getPosition();
		return reply.ok("captain at %.0f, %.0f, %.0f", pos.x, pos.y, pos.z);
	}
	if (strcasecmp(cmd, "near") == 0) {
		const char* what = joinWords(args, 1, text, sizeof(text), &nth);
		Thing* t         = what ? pick(at, what, nth) : nullptr;
		if (!t) return reply.error("no %s on this map", what ? what : "object named");
		const float dist = args.get("dist") ? strtof(args.get("dist"), nullptr) : 60.0f;
		Vector3f spot    = spotBeside(t->mPos, dist, navi->getPosition());
		moveCaptain(at, spot.x, spot.z, true);
		// He looks at his cursor, so turn both. L then turns the camera as well.
		navi->mFaceDir   = atan2f(t->mPos.x - spot.x, t->mPos.z - spot.z);
		Vector3f& cursor = navi->mWhistle->mNaviOffsetVec;
		const float away = sqrtf(cursor.x * cursor.x + cursor.z * cursor.z);
		cursor           = Vector3f(away * sinf(navi->mFaceDir), 0.0f, away * cosf(navi->mFaceDir));
		return reply.ok("beside %s at %.0f, %.0f", t->mName, t->mPos.x, t->mPos.z);
	}
	if (strcasecmp(cmd, "squad") == 0) {
		if (args.has("call")) return reply.ok("%d Pikmin follow the captain", callSquad(at));
		if (args.has("none")) return reply.ok("%d Pikmin left the squad", dismissSquad(at));
		const bool add  = args.word(1) && strcasecmp(args.word(1), "add") == 0;
		const int first = add ? 2 : 1;
		if (!args.word(first)) return reply.error("squad <colour> <n> [leaf|bud|flower], or squad red:40:flower,blue:20");
		SquadSpec squad;
		squad.clear();
		char why[120];
		if (strchr(args.word(first), ':')) snprintf(text, sizeof(text), "%s", args.word(first));
		else
			snprintf(text, sizeof(text), "%s:%s:%s", args.word(first), args.word(first + 1) ? args.word(first + 1) : "0",
			         args.word(first + 2) ? args.word(first + 2) : "leaf");
		if (!squad.parse(text, why, sizeof(why))) return reply.error("squad: %s", why);
		// A Pikmin born in the frame of a death reuses its object, and the game
		// thread then never returns. So the new squad comes with the next try.
		if (!add && dismissSquad(at) > 0) return reply.retry("the old squad is leaving");
		const int born = spawnSquad(at, squad);
		if (born < squad.mTotal) return reply.error("only %d of %d were born, the field is full", born, squad.mTotal);
		return reply.ok("%d Pikmin born", born);
	}
	if (strcasecmp(cmd, "sun") == 0) {
		float ratio;
		if (!args.number(1, &ratio) || ratio < 0.0f || ratio > 1.0f) return reply.error("sun 0 to 1");
		if (!at.mSingle || at.mState != SingleGame::SGS_Game) return reply.error("the sun moves above ground only");
		TimeMgr* clock = gameSystem->mTimeMgr;
		clock->setTime(clock->pcDayStartTime() + ratio * (clock->pcDayEndTime() - clock->pcDayStartTime()));
		return reply.ok("sun %.3f", clock->getSunGaugeRatio());
	}
	if (strcasecmp(cmd, "end_day") == 0) {
		if (!at.mSingle || at.mState != SingleGame::SGS_Game) return reply.error("a day ends above ground only");
		if (gameSystem->paused() || screenBusy()) return reply.retry("the game is paused");
		// The pause menu's "Go to sunset".
		gameSystem->resetFlag(GAMESYS_IsGameWorldActive);
		SingleGame::DayEndArg arg(SingleGame::DayEndState::DETYPE_Normal);
		at.mSingle->mFsm->transit(at.mSingle, SingleGame::SGS_DayEnd, &arg);
		return reply.ok("the day ends");
	}
	if (strcasecmp(cmd, "health") == 0) {
		if (!args.number(1, &navi->mHealth)) return reply.error("health <points>");
		return reply.ok("captain health %.0f", navi->mHealth);
	}
	if (strcasecmp(cmd, "open") == 0) return openScreen(at, args, reply);
	if (strcasecmp(cmd, "spawn") == 0) return spawnThing(at, args, reply);
	if (strcasecmp(cmd, "captain") == 0) {
		if (!hasControl(at)) return reply.retry("the captain is not free yet");
		if (!naviMgr->getAt(1 - navi->mNaviIndex)->isAlive()) return reply.error("the other captain is down");
		gameSystem->mSection->pmTogglePlayer();
		return reply.ok("switching captain");
	}
	if (strcasecmp(cmd, "kill_nearest") == 0) {
		Thing* t = pick(at, "enemy", 1);
		if (!t) return reply.error("no enemy on this map");
		return hurtThing(at, t, -1.0f, reply);
	}
	if (strcasecmp(cmd, "kill") == 0 || strcasecmp(cmd, "hurt") == 0) {
		float damage = -1.0f;
		Args name    = args; // the words point into the original text, which outlives this
		if (strcasecmp(cmd, "hurt") == 0) {
			if (!args.number(args.mCount - 1, &damage)) return reply.error("hurt <thing> <damage>");
			name.mCount--;
		}
		const char* what = joinWords(name, 1, text, sizeof(text), &nth);
		Thing* t         = what ? pick(at, what, nth) : nullptr;
		if (!t) return reply.error("no %s on this map", what ? what : "object named");
		return hurtThing(at, t, damage, reply);
	}
	if (strcasecmp(cmd, "collect") == 0) {
		Onyon* goal = ItemOnyon::mgr ? (gameSystem->mIsInCave ? ItemOnyon::mgr->mPod : ItemOnyon::mgr->mUfo) : nullptr;
		if (!goal) return reply.error("no ship or pod here");
		collectThings(at);
		for (int i = 0; i < sThings.mCount; i++) {
			Thing& t = sThings.mItem[i];
			if (strcmp(t.mClass, "treasure") != 0 && strcmp(t.mClass, "kit_item") != 0) continue;
			Pellet* pellet = static_cast<Pellet*>(t.mCreature);
			if (pellet->mCaptureMatrix) continue;
			InteractSuck suck(goal);
			pellet->stimulate(suck);
			return reply.ok("%s goes to the %s", t.mName, gameSystem->mIsInCave ? "pod" : "ship");
		}
		return reply.error("no loose treasure on this map");
	}
	if (strcasecmp(cmd, "waterwraith") == 0) {
		float seconds;
		if (!args.number(1, &seconds)) return reply.error("waterwraith <seconds>");
		BlackMan::Obj* wraith = gameSystem->mIsInCave ? static_cast<RoomMapMgr*>(mapMgr)->mWraith : nullptr;
		if (!wraith) return reply.error("no Waterwraith on this floor");
		wraith->setTimer(seconds);
		return reply.ok("the Waterwraith falls in %.0f s", seconds);
	}
	return reply.error("unknown command %s", cmd);
}
