// Capitalist Economy -- cargo pay, as plugins\mt_plugin_CapitalistEconomy.dll.
//
// Ported from capitalist_economy\src\dllmain.cpp: the pricing is unchanged; only
// the plumbing moved. Engine discovery, the .usmap export and the ProcessEvent
// hook now belong to the loader, and Ctrl+F10 is its own plugin
// (mt_plugin_VehicleParker.dll). Settings stay in Binaries\Win64\
// capitalist_economy.ini, where they always were.
//
// Recomputes every live cargo's Net_Payment from the cargo's real weight, its
// size and the straight-line distance between pickup and drop-off.
//
// Every kind of income is then multiplied by [Pay] OverallMultiplier (capitalist_income.hpp), and towing has fair prices
// ([Tow], fair_tow_prices.hpp).
//
// It also sets the economy's console variables (employee profit share, depot use, patrol pay..), the [Cvars]
// section of the ini, wherever this machine runs the world: single player, a host, a dedicated server. They are
// written in memory once such a world is up (see findCvars) and read back to check. Anywhere else -- the main
// menu, a client on someone's server -- the game's own values go back, so joining a vanilla server still matches.
// A dedicated server also gets them in Config\UserEngine.ini before the engine reads it (the non-cheat ones take
// there). Not a client: MTNet rewrites that file whole.

#define NOMINMAX
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <mutex>
#include <vector>
#include <cstring>
#include "../include/mt_plugin.hpp"
#include "capitalist_pay.hpp"
#include "capitalist_income.hpp"
#include "fair_tow_prices.hpp"

using namespace mt;

static bool flatPay, stackAll;

struct Cvar { const wchar_t* key; double v; double orig; bool haveOrig; };
static Cvar cvars[] = {
    // The template's policePatrolPointPayment / AreaPayment are now ...Base, beside a per-hour rate
    // (vanilla 300 + 10000/h, 2000 + 20000/h). Its policePatrolPayment has no successor.
    {L"mh.requestRewardsPeriodSeconds", 600}, {L"mh.policePatrolPointPaymentBase", 2000},
    {L"mh.policePatrolAreaPaymentBase", 5000}, {L"mh.refuelEVMinPercentPerSeconds", 0.1}, {L"mh.companyTruckProfitShare", 0.7},
    {L"mh.busCompanyProfitShare", 0.7}, {L"mh.taxiCompanyProfitShare", 0.7}, {L"mh.policeSpikePadDeploySeconds", 1}, {L"mh.policePatrolPointsPerArea", 20},
    {L"mh.policePatrolPointsPerAreaMin", 6}, {L"mh.policePatrolAreaPerZoneMultiplierByPopulation", 4},
    {L"mh.companyDepotStorageUsagePerService", 0.01}, {L"mh.aISpeederSpawnRatio", 400}, {L"mh.invalidPartsDisableEngine", 0},
    {L"mh.invalidPartsDisableLeaderboard", 0}, {L"mh.invalidPartsLifespan", 0}, {L"mh.cargoStackMaxVehicleHeight", 840},
    // Town status (the user, 2026-11-20): every category up to 100% (vanilla food/bus 1, garbage/patrol/taxi 0.2),
    // the bonus paid at the full ratio (0.2) and up to all five stacked (cap 0.3).
    {L"mh.populationBonusByFood", 1}, {L"mh.populationBonusByBus", 1}, {L"mh.populationBonusByGarbage", 1},
    {L"mh.populationBonusByPatrol", 1}, {L"mh.populationBonusByTaxi", 1},
    {L"mh.populationPaymentBonusMultiplier", 1}, {L"mh.populationPaymentBonusMax", 5}};
static bool onServer;
static uintptr_t systemCDO, fRead;

static bool isDedicated() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return wcsstr(exe, L"MotorTownServer") != nullptr;
}

static void readCvarSettings() {
    for (Cvar& c : cvars) c.v = iniNum(L"capitalist_economy.ini", L"Cvars", c.key, c.v);
}

static void writeCvars() {
    std::wstring dir = gameDir() + L"..\\..\\Config";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring path = dir + L"\\UserEngine.ini";
    for (Cvar& c : cvars) {
        wchar_t text[32];
        swprintf_s(text, L"%g", c.v);
        WritePrivateProfileStringW(L"ConsoleVariables", c.key, text, path.c_str());
    }
}

static float readCvar(const wchar_t* key) {
    struct { const wchar_t* data; int num, max; } in = {key, (int)wcslen(key) + 1, (int)wcslen(key) + 1};
    unsigned char p[0x40] = {0};
    memcpy(p + off(fRead, "VariableName"), &in, sizeof in);
    api->process_event(systemCDO, fRead, p);
    float out = 0;
    memcpy(&out, p + off(fRead, "ReturnValue"), 4);
    return out;
}

// Most of these are ECVF_Cheat, which a shipping build will not set from the console or an ini,
// so their values are written where the variable keeps them. Each TAutoConsoleVariable is built
// by `lea rdx, name ... call [rax+10h or 18h]` (RegisterConsoleVariable, float or int), then the
// result goes to the global: `mov rdx, rax; lea rcx, global; call` or `mov [global+8], rax`.
// The global holds the variable at +8 and its TConsoleVariableData (the game and render thread
// copies) at +10h. Anything that does not read back as the game's own value is left alone.
struct Site { uintptr_t data; bool isInt; };
static std::unordered_map<std::wstring, Site> findCvars() {
    std::unordered_map<std::wstring, Site> out;
    auto base = (const uint8_t*)api->module_base();
    auto nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const uint8_t *text = nullptr, *rdata = nullptr;
    size_t textN = 0, rdataN = 0;
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int s = 0; s < nt->FileHeader.NumberOfSections; s++, sec++) {
        if (!memcmp(sec->Name, ".text", 6)) { text = base + sec->VirtualAddress; textN = sec->Misc.VirtualSize; }
        if (!memcmp(sec->Name, ".rdata", 7)) { rdata = base + sec->VirtualAddress; rdataN = sec->Misc.VirtualSize; }
    }
    if (!text || !rdata) return out;
    std::unordered_map<uintptr_t, const wchar_t*> names;
    for (Cvar& c : cvars) {
        size_t n = (wcslen(c.key) + 1) * 2;
        for (size_t i = 0; i + n <= rdataN; i += 2)
            if (!memcmp(rdata + i, c.key, n)) { names[(uintptr_t)(rdata + i)] = c.key; break; }
    }
    auto rip = [](const uint8_t* at, int len) { return (uintptr_t)(at + len) + *(const int32_t*)(at + len - 4); };
    for (size_t i = 0; i + 0x60 < textN; i++) {
        const uint8_t* p = text + i;
        if (p[0] != 0x48 || p[1] != 0x8D || p[2] != 0x15) continue;  // lea rdx, [rip+x]
        auto hit = names.find(rip(p, 7));
        if (hit == names.end()) continue;
        const uint8_t* call = nullptr;
        for (int k = 7; k < 0x30 && !call; k++)
            if (p[k] == 0xFF && p[k + 1] == 0x50 && (p[k + 2] == 0x10 || p[k + 2] == 0x18)) call = p + k;
        if (!call) continue;
        const uint8_t* q = call + 3;
        uintptr_t global = 0;
        if (!memcmp(q, "\x48\x8B\xD0\x48\x8D\x0D", 6)) global = rip(q + 3, 7);
        else for (int k = 0; k < 0x20 && !global; k++)
            if (q[k] == 0x48 && q[k + 1] == 0x89 && q[k + 2] == 0x05) global = rip(q + k, 7) - 8;
        uintptr_t data = global ? get<uintptr_t>(global + 0x10) : 0;
        if (data) out[hit->second] = {data, call[2] == 0x18};
    }
    return out;
}

// Game thread. restore = false: our values (the game's own are kept first); true: the game's own back.
static bool cvarsApplied;
// 11-29: the scan reads the whole exe image (a 0.35-0.7 s frame when it ran here, on the game thread): it runs on the
// plugin's own thread once the engine is up; until it is done, applying waits (worldPass retries every 10 s).
static std::unordered_map<std::wstring, Site> sites;
static volatile LONG sitesReady;
static void applyCvars(bool restore) {
    if (!sitesReady) return;
    int wrong = 0, n = 0;
    static bool mtnet = !iniDisabled(L"mt_net.ini");
    for (Cvar& c : cvars) {
        // A variable the player's MTNet template sets is theirs (2026-11-26: our 840 overrode its stack height).
        if (mtnet && !iniGet(L"mt_net.ini", L"CVars", c.key).empty()) {
            if (!restore && !c.haveOrig) MT_LOG("cvar %ls: left to MTNet's template", c.key);
            c.haveOrig = false;
            continue;
        }
        float now = readCvar(c.key);
        if (!restore && !c.haveOrig) { c.orig = now; c.haveOrig = true; MT_LOG("cvar %ls: game's %g, ours %g", c.key, now, c.v); }
        if (restore && !c.haveOrig) continue;
        n++;
        double want = restore ? c.orig : c.v;
        auto s = sites.find(c.key);
        if (fabs(now - want) >= 1e-4 && s != sites.end()) {
            bool same = s->second.isInt ? get<int32_t>(s->second.data) == (int32_t)now : get<float>(s->second.data) == now;
            if (!same) MT_LOG("cvar %ls: its data does not read %g, left alone", c.key, now);
            else if (s->second.isInt) { int32_t v[2] = {(int32_t)llround(want), (int32_t)llround(want)}; wr(s->second.data, v, 8); }
            else { float v[2] = {(float)want, (float)want}; wr(s->second.data, v, 8); }
        }
        float out = readCvar(c.key);
        if (fabs(out - want) < 1e-4) continue;
        wrong++;
        MT_LOG("cvar %ls is %g, wanted %g%s", c.key, out, want, s == sites.end() ? " (not a registered variable here)" : "");
    }
    cvarsApplied = !restore;
    MT_LOG("console variables %s: %d of %d took, %d found in the exe", restore ? "back to the game's" : "set", n - wrong, n, (int)sites.size());
}

// Writes go through the game thread (2026-11-12 crash hunt): the worker reads on its own thread, but a write from there
// could land in a table row or cargo the game freed a moment before (tables are rebuilt at load, cargos come and go).
// Each write carries the object it belongs to and, for a row, the slot that pointed at it; both are checked again on
// the game thread just before writing.
struct WriteOp { int idx; uintptr_t obj, addr, check, expect; unsigned char b[16]; int n; };
static std::mutex wopLock;
static std::vector<WriteOp> wops;
static void queueWrite(int idx, uintptr_t obj, uintptr_t addr, const void* v, int n, uintptr_t check = 0, uintptr_t expect = 0) {
    WriteOp w{idx, obj, addr, check, expect, {}, n > 16 ? 16 : n};
    memcpy(w.b, v, w.n);
    std::lock_guard<std::mutex> g(wopLock);
    wops.push_back(w);
}
static void applyWrites(void*) {
    std::vector<WriteOp> w;
    { std::lock_guard<std::mutex> g(wopLock); w.swap(wops); }
    for (auto& op : w) {
        if (api->object(op.idx) != op.obj) continue;                   // gone (or destroyed) since it was read
        if (op.check && get<uintptr_t>(op.check) != op.expect) continue;  // the row slot no longer points at that row
        wr(op.addr, op.b, op.n);
    }
}
static void flushWrites() {
    bool any;
    { std::lock_guard<std::mutex> g(wopLock); any = !wops.empty(); }
    if (any && api->game_thread_ready()) api->run_on_game_thread(applyWrites, nullptr);
}

// ---- Storage: every delivery point's capacity times [Storage] Multiplier, any map or mod's points ----
// (the old Quattro Storage pak overrode each point blueprint, broke every update and missed mods' points).
// A point keeps capacity in MaxStorage, StorageConfigs[].MaxStorage (what it holds per cargo), DemandConfigs /
// DefaultDemandConfigs / Net_DemandConfigsOverride[].MaxStorage (what it takes in) and the runtime per-config
// Net_StorageConfigMaxStorageOverrides. Each int is raised once from its vanilla value, remembered by address. A value
// that changed since is the game's own (an override rolled again) and is raised again, unless it is already beyond
// anything vanilla had there -- then the game rolled it from our raised config and it stays.
// Host only (HasAuthority): a client is sent the server's numbers.
static double storageMul = 10;
static uintptr_t cPoint, fHasAuth;
static int pMax = -1, pStore = -1, pDem = -1, pDemDef = -1, pDemNet = -1, pOv = -1, sStoreMax = -1, sStoreSize = 0, sDemMax = -1, sDemSize = 0;
static std::mutex ptLock;
static std::vector<std::pair<int, uintptr_t>> points;           // object index, point
static std::unordered_map<uintptr_t, std::pair<int, int>> raised;  // address -> (vanilla, what we wrote)
static int storageWrites;

static void raise(uintptr_t at, int vanillaCap = 0) {
    int v = get<int>(at, 0);
    auto it = raised.find(at);
    if (it != raised.end() && it->second.second == v) return;  // still ours
    int orig = it != raised.end() ? it->second.first : v;
    if (v <= 0) return;  // 0: the point's default / none -- nothing to scale
    if (it != raised.end() && v > (vanillaCap > orig ? vanillaCap : orig)) { raised[at] = {orig, v}; return; }  // rolled from ours
    double want = v * storageMul;
    int w = want > 2e9 ? 2000000000 : (int)llround(want);
    wr(at, &w, 4);
    raised[at] = {it != raised.end() ? orig : v, w};
    storageWrites++;
}
static void raiseArray(uintptr_t pt, int arr, int stride, int field, std::vector<int>* caps = nullptr) {
    if (arr < 0 || field < 0 || stride <= 0) return;
    uintptr_t d = get<uintptr_t>(pt + arr); int n = get<int>(pt + arr + 8);
    for (int i = 0; i < n && i < 256; i++) {
        uintptr_t at = d + (uintptr_t)i * stride + field;
        if (caps) { auto r = raised.find(at); caps->push_back(r != raised.end() ? r->second.first : get<int>(at, 0)); }
        raise(at);
    }
}
// ---- Town credit (2026-11-20): NPC company work counts toward town status, by the game's own rules ----
// The user's call: what a player could raise, an NPC raises too. A bus at a stop raises the bus rate of the stop's
// town; garbage cargo landing in a point's stock raises that town's garbage rate. Food is the game's own: the town
// recomputes it each update from its supermarkets, so it is only logged here (stock and level) until the log shows
// whether NPC food deliveries reach a supermarket. Player buses are skipped: the game credits those itself.
// Zone rates: MotorTownGameState.Net_HotState.ZoneStates[] (MTZoneState), keyed by the ZoneKey of an MTAreaVolume,
// which bus stops and delivery points both point at (ZoneVolume). The rates are 0..1 and drain over time.
static uintptr_t cGameState, cArea, cStop, fIsPC, gsObj;
static int gsIdx = -1, gHot = -1, hZones = -1, zSize = 0, zFood = -1, zBus = -1, zTaxi = -1, zPatrol = -1, zGarbage = -1, zRes = -1;
static int aKey = -1, stopZone = -1, ptZone = -1, ptIn = -1, entSize = 0, entAmount = -1, ptFood = -1;
static double kBus = 0.02, kGarbage = 0.01;
static std::unordered_map<uint32_t, uint8_t> cargoTypes;   // cargo key (FName index) -> EDeliveryCargoType
static std::unordered_map<uint64_t, int> stockSeen;        // point ^ key -> amount last seen
enum { kTypeGarbage = 12, kTypeFood = 14 };
static int townCredits;

static uintptr_t zoneOf(uintptr_t vol) {  // the town entry of an area volume, 0 if none
    if (!vol || aKey < 0 || !gsObj || api->object(gsIdx) != gsObj) return 0;
    uint64_t key = get<uint64_t>(vol + aKey);
    uintptr_t d = get<uintptr_t>(gsObj + gHot + hZones); int n = get<int>(gsObj + gHot + hZones + 8);
    for (int z = 0; z < n && z < 64; z++)
        if (get<uint64_t>(d + (uintptr_t)z * zSize) == key) return d + (uintptr_t)z * zSize;
    return 0;
}
// Bus is not stored like taxi/garbage/patrol: every update the town sets it from its own passenger history (0.7.21:
// served / (served + missed); before, 1 - residents without transport / residents needing it), so a credit written here
// was gone a second later. The patch makes that store keep the higher of the game's figure and what is there:
//     test edx,edx | jle zero | movd, movd, cvtdq2ps, cvtdq2ps | divss xmm1,xmm0 | jmp on | zero: movaps xmm1,xmm9
//  -> cvtsi2ss xmm1,eax | test edx,edx | jle max | cvtsi2ss xmm0,edx | divss xmm1,xmm0 | max: maxss xmm1,[rbx+44] | nop7
// eax (served) is 0 when edx (the total) is, so the empty case still gives 0. NPC bus credit then stays, and worldPass
// drains it at [Town] BusDecayPerSecond so it falls back to the game's own figure over time.
static double kBusDecay = 5.55556e-5;  // the game's taxi and garbage drain: 0.2 an hour
static bool busPatched;
static void patchBus() {
    auto hits = find_sig("85 D2 7E 14 66 0F 6E C8 66 0F 6E C2 0F 5B C9 0F 5B C0 F3 0F 5E C8 EB 04 41 0F 28 C9 89 53 48 4C 8D 4C 24 ?? "
                         "48 8D 54 24 ?? F3 0F 11 4B 44");
    if (hits.size() != 1) { MT_LOG("town credit: bus store not found (%d matches) -- NPC buses cannot raise bus here", (int)hits.size()); return; }
    uintptr_t at = hits[0];
    const uint8_t b[28] = {0xF3, 0x0F, 0x2A, 0xC8, 0x85, 0xD2, 0x7E, 0x08, 0xF3, 0x0F, 0x2A, 0xC2, 0xF3, 0x0F, 0x5E, 0xC8,
                           0xF3, 0x0F, 0x5F, 0x4B, 0x44, 0x0F, 0x1F, 0x80, 0, 0, 0, 0};
    busPatched = api->patch_bytes(at, b, sizeof b) != 0;
    MT_LOG("town credit: bus store %s at %llx", busPatched ? "patched (keeps the higher figure)" : "PATCH FAILED", (unsigned long long)(at - api->module_base() + 0x140000000ull));
}
// Game thread, every 10 s: NPC bus credit drains back toward the game's own figure (it is restored each update).
static void drainBus(double seconds) {
    if (!busPatched || !gsObj || api->object(gsIdx) != gsObj || zBus < 0) return;
    uintptr_t d = get<uintptr_t>(gsObj + gHot + hZones); int n = get<int>(gsObj + gHot + hZones + 8);
    for (int z = 0; z < n && z < 64; z++) {
        uintptr_t at = d + (uintptr_t)z * zSize + zBus;
        float v = get<float>(at), w = (float)(v - kBusDecay * seconds);
        if (v > 0) { if (w < 0) w = 0; wr(at, &w, 4); }
    }
}

static void credit(uintptr_t zone, int field, double amount, const char* what, const char* by) {
    if (!zone || field < 0 || amount <= 0) return;
    float was = get<float>(zone + field);
    float now = (float)(was + amount > 1 ? 1 : was + amount);
    if (now == was) return;
    wr(zone + field, &now, 4);
    townCredits++;
    MT_LOG("town %s: %s %.3f -> %.3f (%s)", fname(zone).c_str(), what, was, now, by);
}
static void findGameState() {
    if (gsObj && api->object(gsIdx) == gsObj) return;
    gsObj = 0;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (o && !isCDO(o) && api->is_a(classOf(o), cGameState)) { gsObj = o; gsIdx = i; return; }
    }
}
static void logTowns() {
    if (!gsObj || api->object(gsIdx) != gsObj || zSize <= 0) return;
    uintptr_t d = get<uintptr_t>(gsObj + gHot + hZones); int num = get<int>(gsObj + gHot + hZones + 8);
    std::string s;
    for (int z = 0; z < num && z < 64; z++) {
        uintptr_t e = d + (uintptr_t)z * zSize;
        char b[160];
        snprintf(b, sizeof b, " | %s food %.3f bus %.3f taxi %.3f patrol %.3f garbage %.3f", fname(e).c_str(),
                 get<float>(e + zFood), get<float>(e + zBus), get<float>(e + zTaxi), get<float>(e + zPatrol), get<float>(e + zGarbage));
        s += b;
    }
    MT_LOG("towns (%d), %d NPC credits so far:%s", num, townCredits, s.c_str());
}
// Game thread, inside ProcessEvent: a bus reached a stop (a server call, so this machine runs the world).
static int onBusStop(uintptr_t comp, uintptr_t, void* parms, void*) {
    uintptr_t bus = comp ? outerOf(comp) : 0, stop = parms ? *(uintptr_t*)parms : 0;
    if (!bus || !stop || stopZone < 0) return 0;
    struct { bool ret; } pc = {false};
    if (fIsPC) api->process_event(bus, fIsPC, &pc);
    if (pc.ret) return 0;  // a player's bus: the game credits it
    findGameState();
    credit(zoneOf(get<uintptr_t>(stop + stopZone)), zBus, kBus, "bus", objName(bus).c_str());
    return 0;
}
// Game thread, from worldPass: garbage cargo that arrived in a point's stock since the last look.
static void creditStock(uintptr_t pt, bool logFood) {
    if (ptIn < 0 || entSize <= 0 || entAmount < 0) return;
    uintptr_t d = get<uintptr_t>(pt + ptIn); int n = get<int>(pt + ptIn + 8);
    int food = 0;
    for (int i = 0; i < n && i < 128; i++) {
        uintptr_t e = d + (uintptr_t)i * entSize;
        uint32_t key = get<uint32_t>(e); int amount = get<int>(e + entAmount);
        auto t = cargoTypes.find(key);
        uint8_t type = t != cargoTypes.end() ? t->second : 0;
        if (type == kTypeFood) food += amount;
        if (type != kTypeGarbage) continue;
        uint64_t k = (uint64_t)pt ^ ((uint64_t)key << 48);
        auto seen = stockSeen.find(k);
        if (seen != stockSeen.end() && amount > seen->second)
            credit(zoneOf(get<uintptr_t>(pt + ptZone)), zGarbage, (amount - seen->second) * kGarbage, "garbage", objName(pt).c_str());
        stockSeen[k] = amount;
    }
    if (logFood) MT_LOG("supermarket %s: food stock %d, food level %.3f", objName(pt).c_str(), food, ptFood >= 0 ? get<float>(pt + ptFood) : -1.f);
}
// Taxi: an NPC-driven fare (Server_ReservedAICon set, no player) that arrived raises the taxi rate of the town its
// drop-off lies in. Towns are found by the bounds of their area volumes (MTAreaVolume, ZoneKey), read once a world.
static uintptr_t cPass, fBounds;
static int psType = -1, psArrived = -1, psAI = -1, psPlayer = -1, psDest = -1, bOrigin = -1, bExtent = -1;
static double kTaxi = 0.02;
struct ZoneBox { uint64_t key; double x0, y0, x1, y1; };
static std::vector<ZoneBox> zoneBoxes;
static uintptr_t boxesFor;  // the game state the boxes were read in
static std::mutex fareLock;
static std::vector<std::pair<double, double>> fares;  // drop-offs waiting for credit
static void readZoneBoxes() {
    zoneBoxes.clear(); boxesFor = gsObj;
    if (!cArea || !fBounds || bOrigin < 0 || bExtent < 0) return;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || !api->is_a(classOf(o), cArea)) continue;
        uint64_t key = get<uint64_t>(o + aKey);
        if (!key) continue;
        alignas(16) unsigned char p[96] = {0};
        api->process_event(o, fBounds, p);
        const double* c = (const double*)(p + bOrigin); const double* e = (const double*)(p + bExtent);
        zoneBoxes.push_back({key, c[0] - e[0], c[1] - e[1], c[0] + e[0], c[1] + e[1]});
    }
    MT_LOG("town credit: %d town areas", (int)zoneBoxes.size());
}
static uintptr_t zoneAt(double x, double y) {  // the smallest town area holding the point
    const ZoneBox* best = nullptr;
    for (auto& b : zoneBoxes)
        if (x >= b.x0 && x <= b.x1 && y >= b.y0 && y <= b.y1 && (!best || (b.x1 - b.x0) * (b.y1 - b.y0) < (best->x1 - best->x0) * (best->y1 - best->y0))) best = &b;
    if (!best || !gsObj) return 0;
    uintptr_t d = get<uintptr_t>(gsObj + gHot + hZones); int n = get<int>(gsObj + gHot + hZones + 8);
    for (int z = 0; z < n && z < 64; z++)
        if (get<uint64_t>(d + (uintptr_t)z * zSize) == best->key) return d + (uintptr_t)z * zSize;
    return 0;
}
static void creditFares(void*) {
    std::vector<std::pair<double, double>> f;
    { std::lock_guard<std::mutex> g(fareLock); f.swap(fares); }
    findGameState();
    if (!gsObj) return;
    struct { bool ret; } auth = {false};
    if (fHasAuth) api->process_event(gsObj, fHasAuth, &auth);
    if (!auth.ret) return;
    if (boxesFor != gsObj || zoneBoxes.empty()) readZoneBoxes();
    for (auto& [x, y] : f) credit(zoneAt(x, y), zTaxi, kTaxi, "taxi", "NPC taxi fare");
}
static void scanFares() {  // worker thread: reads only; credits go to the game thread
    static std::unordered_map<uintptr_t, bool> was;  // passenger component -> arrived when last seen
    std::unordered_map<uintptr_t, bool> now;
    bool any = false;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || !api->is_a(classOf(o), cPass)) continue;
        if (get<uint8_t>(o + psType) != 2) continue;  // EMTPassengerType::Taxi
        bool arrived = get<uint8_t>(o + psArrived) != 0;
        now[o] = arrived;
        auto w = was.find(o);
        if (!arrived || (w != was.end() && w->second)) continue;
        if (!get<uintptr_t>(o + psAI) || get<uintptr_t>(o + psPlayer)) continue;  // not an NPC driver's fare
        double dst[3];
        if (!rd(o + psDest, dst, 24)) continue;
        { std::lock_guard<std::mutex> g(fareLock); fares.push_back({dst[0], dst[1]}); }
        any = true;
    }
    was.swap(now);
    if (any && api->game_thread_ready()) api->run_on_game_thread(creditFares, nullptr);
}
static void townTick(void*) { findGameState(); logTowns(); }
static DWORD WINAPI townThread(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    cGameState = api->find_object("Class", "MotorTownGameState", "/Script/MotorTown");
    cArea = api->find_object("Class", "MTAreaVolume", "/Script/MotorTown");
    cStop = api->find_object("Class", "MTBusStop", "/Script/MotorTown");
    fIsPC = api->find_object("Function", "IsPlayerControlled", "Pawn");
    uintptr_t sHot = api->find_object("ScriptStruct", "MTGameHotState", "/Script/MotorTown");
    uintptr_t sZone = api->find_object("ScriptStruct", "MTZoneState", "/Script/MotorTown");
    uintptr_t sEnt = api->find_object("ScriptStruct", "MTInventoryEntry", "/Script/MotorTown");
    uintptr_t cDP = api->find_object("Class", "MTDeliveryPoint", "/Script/MotorTown");
    if (cGameState) gHot = off(cGameState, "Net_HotState");
    if (sHot) hZones = off(sHot, "ZoneStates");
    if (sZone) {
        zSize = get<int>(sZone + L().struct_child_props + 8);
        zFood = off(sZone, "FoodSupplyRate"); zBus = off(sZone, "BusTransportRate"); zTaxi = off(sZone, "TaxiTransportRate");
        zPatrol = off(sZone, "PolicePatrolRate"); zGarbage = off(sZone, "GarbageCollectRate"); zRes = off(sZone, "NumResidents");
    }
    if (cArea) aKey = off(cArea, "ZoneKey");
    if (cStop) stopZone = off(cStop, "ZoneVolume");
    if (cDP) { ptZone = off(cDP, "ZoneVolume"); ptIn = off(cDP, "Net_InputInventory"); ptFood = off(cDP, "Net_ProductionLocalFoodSupply"); }
    if (sEnt) { entSize = get<int>(sEnt + L().struct_child_props + 8); entAmount = off(sEnt, "Amount"); }
    cPass = api->find_object("Class", "MTPassengerComponent", "/Script/MotorTown");
    fBounds = api->find_object("Function", "GetActorBounds", "Actor");
    if (cPass) {
        psType = off(cPass, "Net_PassengerType"); psArrived = off(cPass, "Net_bArrived"); psAI = off(cPass, "Server_ReservedAICon");
        psPlayer = off(cPass, "Net_ReservedPlayerState"); psDest = off(cPass, "Net_DestinationLocation");
    }
    if (fBounds) { bOrigin = off(fBounds, "Origin"); bExtent = off(fBounds, "BoxExtent"); }
    kTaxi = iniNum(L"capitalist_economy.ini", L"Town", L"TaxiPerFare", 0.02);
    bool taxiOn = kTaxi > 0 && cPass && psType >= 0 && psArrived >= 0 && psAI >= 0 && psPlayer >= 0 && psDest >= 0;
    MT_LOG("town credit: taxi %g a fare%s | passenger type+%x arrived+%x ai+%x player+%x dest+%x | bounds origin+%x extent+%x",
           kTaxi, taxiOn ? "" : " (off)", psType, psArrived, psAI, psPlayer, psDest, bOrigin, bExtent);
    kBus = iniNum(L"capitalist_economy.ini", L"Town", L"BusPerStop", 0.02);
    kBusDecay = iniNum(L"capitalist_economy.ini", L"Town", L"BusDecayPerSecond", 5.55556e-5);
    if (kBus > 0) patchBus();
    kGarbage = iniNum(L"capitalist_economy.ini", L"Town", L"GarbagePerUnit", 0.01);
    MT_LOG("town credit: bus %g a stop, garbage %g a unit | hot+%x zones+%x zone %x bytes bus+%x garbage+%x | area key+%x stop zone+%x point zone+%x in+%x food+%x entry %x amount+%x",
           kBus, kGarbage, gHot, hZones, zSize, zBus, zGarbage, aKey, stopZone, ptZone, ptIn, ptFood, entSize, entAmount);
    const char* fn[] = {"ServerOnArriveBusStop"};
    bool watching = false;
    for (int t = 0; !api->stopping(); t++) {
        if (!watching && kBus > 0 && (watching = api->watch_functions(fn, 1, onBusStop, nullptr) != 0)) MT_LOG("town credit: watching bus stops");
        if (taxiOn && t % 2 == 0) scanFares();
        if (t % 60 == 59 && api->game_thread_ready()) api->run_on_game_thread(townTick, nullptr);
        Sleep(1000);
    }
    return 0;
}

static bool storageOn, cvarsOn;
// Game thread, every 10 s. A world with delivery points that this machine has authority over is single player,
// a host or a dedicated server: the settings go on there. No points (the main menu) or no authority (a client on
// someone's server): the game's own values go back before anything can be compared with a server.
static void worldPass(void*) {
    std::vector<std::pair<int, uintptr_t>> pts;
    { std::lock_guard<std::mutex> g(ptLock); pts = points; }
    struct { bool ret; } auth = {false};
    if (!pts.empty() && api->object(pts[0].first) == pts[0].second) api->process_event(pts[0].second, fHasAuth, &auth);
    if (cvarsOn && auth.ret != cvarsApplied) applyCvars(!auth.ret);
    if (auth.ret && kGarbage > 0) {
        static int pass;
        bool logFood = ++pass % 6 == 0;  // once a minute
        findGameState();
        drainBus(10);
        for (auto& [idx, pt] : pts)
            if (api->object(idx) == pt) creditStock(pt, logFood && objName(classOf(pt)).find("Supermarket") != std::string::npos);
    }
    if (!storageOn || !auth.ret) return;
    int before = storageWrites;
    for (auto& [idx, pt] : pts) {
        if (api->object(idx) != pt) continue;  // gone since the list was made
        if (pMax >= 0) raise(pt + pMax);
        std::vector<int> caps;  // the configs' vanilla capacities: the ceiling for each runtime override
        raiseArray(pt, pStore, sStoreSize, sStoreMax, &caps);
        raiseArray(pt, pDem, sDemSize, sDemMax);
        raiseArray(pt, pDemDef, sDemSize, sDemMax);
        raiseArray(pt, pDemNet, sDemSize, sDemMax);
        if (pOv >= 0) {
            uintptr_t d = get<uintptr_t>(pt + pOv); int n = get<int>(pt + pOv + 8);
            static int shown;  // shortcut: the override's rule is guessed (rolled from MaxStorageRandomRange); these lines show it
            if (n > 0 && shown < 12 && !raised.count(d)) {
                shown++;
                std::string s;
                for (int i = 0; i < n && i < 8; i++) s += std::to_string(get<int>(d + 4ull * i)) + "/" + std::to_string(i < (int)caps.size() ? caps[i] : -1) + " ";
                MT_LOG("storage overrides on %s (override/config): %s", objName(pt).c_str(), s.c_str());
            }
            for (int i = 0; i < n && i < 256; i++) raise(d + 4ull * i, i < (int)caps.size() ? caps[i] * 5 : 0);  // vanilla rolls up to 5 (2-5)
        }
    }
    if (storageWrites != before) MT_LOG("storage x%g: %d capacities raised on %d points (%d in all)", storageMul, storageWrites - before, (int)pts.size(), storageWrites);
}

static DWORD WINAPI run(LPVOID) {
    MT_LOG("Capitalist Economy loaded: pay by straight line, weight, size and fragility");
    if (!api->wait_engine(INFINITE)) { MT_LOG("FAILED: loader found no engine -- pay stays vanilla"); return 0; }

    uintptr_t cargo = api->find_object("Class", "MTCargo", "/Script/MotorTown");
    int oKey = off(cargo, "Net_CargoKey"), oW = off(cargo, "Net_Weight"), oDmg = off(cargo, "Net_Damage"),
        oId = off(cargo, "Net_DeliveryId"), oDst = off(cargo, "Net_DestinationLocation"),
        oSrc = off(cargo, "Net_SenderAbsoluteLocation"), oOne = off(cargo, "Net_SingleCargoPayment"),
        oPay = off(cargo, "Net_Payment"), oMesh = off(cargo, "Mesh");
    MT_LOG("offsets: key %x weight %x dmg %x id %x dst %x src %x single %x pay %x", oKey, oW, oDmg, oId, oDst, oSrc, oOne, oPay);

    // ---- the job list: MTDeliverySystem.Deliveries is a TArray<MTDelivery> ----
    uintptr_t sysCls = api->find_object("Class", "MTDeliverySystem", "/Script/MotorTown");
    uintptr_t delStruct = api->find_object("ScriptStruct", "MTDelivery", "/Script/MotorTown");
    int oDeliveries = off(sysCls, "Deliveries"), dId = off(delStruct, "ID"), dPath = off(delStruct, "PathDistance");
    int dSize = get<int>(delStruct + L().struct_child_props + 8);  // UStruct::PropertiesSize follows ChildProperties
    MT_LOG("jobs: deliveries+%x | MTDelivery size %x id+%x path+%x", oDeliveries, dSize, dId, dPath);
    bool jobsOk = oDeliveries >= 0 && dSize > 0 && dId >= 0 && dPath >= 0;
    if (!jobsOk) MT_LOG("FAILED: job list layout -- pay stays vanilla");

    // ---- mass and size of the cargo mesh, by reflection ----
    int oBody = off(api->find_object("Class", "PrimitiveComponent", "/Script/Engine"), "BodyInstance");
    int oMass = off(api->find_object("ScriptStruct", "BodyInstance", "/Script/Engine"), "MassInKgOverride");
    int oStatic = off(api->find_object("Class", "StaticMeshComponent", "/Script/Engine"), "StaticMesh");
    int oExt = off(api->find_object("Class", "StaticMesh", "/Script/Engine"), "ExtendedBounds");
    int oBox = off(api->find_object("ScriptStruct", "BoxSphereBounds", "/Script/CoreUObject"), "BoxExtent");
    MT_LOG("mesh: mesh+%x body+%x mass+%x static+%x extbounds+%x boxextent+%x", oMesh, oBody, oMass, oStatic, oExt, oBox);

    // ---- cargo rows, read from the loaded tables (any mod's edits included) ----
    struct Row { float perKm = 0, fragile = 0; int flags = 0; double base = 0, atMax = 1, kgMin = 0, kgMax = 0; };
    std::unordered_map<uint32_t, Row> rows;  // FName index -> row
    auto loadRows = [&]() {
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t t = api->object(i);
            if (!t || isCDO(t)) continue;
            std::string cn = objName(classOf(t));
            if (cn != "DataTable" && cn != "CompositeDataTable") continue;
            // RowStruct: first pointer to a ScriptStruct; RowMap (TMap<FName, uint8*>) right after it
            int rs = -1; uintptr_t st = 0;
            for (int x = 0x28; x <= 0x48 && rs < 0; x += 8) {
                uintptr_t q = get<uintptr_t>(t + x);
                if (q && objName(classOf(q)) == "ScriptStruct") { rs = x; st = q; }
            }
            if (rs < 0 || objName(st) != "CargoRow") continue;  // any table of cargo rows: mods name theirs anything
            int rSqrt = flatPay ? off(st, "PaymentSqrtRatio") : -1;
            // Written whole, so only when it has its byte to itself and is no bitfield.
            int rStack = off(st, "bAllowStacking");
            if (rStack == off(st, "bUseDamage")) { MT_LOG("bAllowStacking is a bitfield here -- stacking left as it is"); rStack = -1; }
            if (!stackAll) rStack = -1;
            int rPer = off(st, "PaymentPer1Km"), rFrag = off(st, "Fragile"), rFlags = off(st, "CargoFlags");
            int rType = off(st, "CargoType");
            int rBase = off(st, "BasePayment"), rMax = off(st, "PaymentPer1KmMultiplierByMaxWeight"), rKg = off(st, "WeightRange");
            uintptr_t el = get<uintptr_t>(t + rs + 8); int num = get<int>(t + rs + 16);
            int got = 0, flat = 0, stacked = 0;
            for (int j = 0; j < num && j < 4096; j++) {  // TSetElement: FName, uint8*, hash links = 24 bytes
                uint32_t key = get<uint32_t>(el + 24ull * j); uintptr_t row = get<uintptr_t>(el + 24ull * j + 8);
                if (!row || name(key).empty()) continue;  // free slot
                Row r; r.perKm = rPer >= 0 ? get<float>(row + rPer) : 0; r.fragile = rFrag >= 0 ? get<float>(row + rFrag) : 0;
                r.flags = rFlags >= 0 ? get<int>(row + rFlags) : 0;
                if (r.perKm < 0 || r.perKm > 1e6) continue;
                if (rBase >= 0 && rMax >= 0 && rKg >= 0) {
                    r.base = (double)get<int64_t>(row + rBase); r.atMax = get<float>(row + rMax);
                    r.kgMin = get<double>(row + rKg); r.kgMax = get<double>(row + rKg + 8);
                }
                rows[key] = r; got++;
                if (rType >= 0) cargoTypes[key] = get<uint8_t>(row + rType);
                // the volume discount: the more a load holds, the less each unit pays. 0 turns
                // it off, as vanilla's one-off loads (transformers, the big tank) already do.
                float zero = 0;
                uintptr_t slot = el + 24ull * j + 8;
                if (rSqrt >= 0 && get<float>(row + rSqrt) != 0) { queueWrite(i, t, row + rSqrt, &zero, 4, slot, row); flat++; }
                uint8_t yes = 1;
                if (rStack >= 0 && !get<uint8_t>(row + rStack)) { queueWrite(i, t, row + rStack, &yes, 1, slot, row); stacked++; }
            }
            flushWrites();
            MT_LOG("table %s: %d rows, volume discount off on %d, stacking on for %d (struct %s, perKm+%x fragile+%x flags+%x)", objName(t).c_str(), got, flat, stacked, objName(st).c_str(), rPer, rFrag, rFlags);
        }
    };

    // ---- settings: capitalist_economy.ini in Binaries\Win64, written with defaults if absent ----
    struct { const wchar_t* key; double v; } cfg[] = {
        { L"CurveAt1t", 435 }, { L"CurveExponent", 0.6 }, { L"DimKgPerM3", 250 },
        { L"OversizeBonus", 1.5 }, { L"NudgeMin", 0.85 }, { L"NudgeMax", 1.3 },
        { L"RoadShare", 0.5 }, { L"Enabled", 1 }, { L"FlatPay", 1 }, { L"StackAll", 1 },
        { L"RoadSpeed", 80 }, { L"OffroadSpeed", 40 }, { L"OffroadBonus", 1.5 } };
      for (auto& c : cfg) {
          c.v = iniNum(L"capitalist_economy.ini", L"Pay", c.key, c.v);
          MT_LOG("setting %ls = %g", c.key, c.v);
      }
    systemCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fRead = api->find_object("Function", "GetConsoleVariableFloatValue", "KismetSystemLibrary");
    double kA = cfg[0].v, kE = cfg[1].v, kDim = cfg[2].v, kOver = cfg[3].v, kNMin = cfg[4].v, kNMax = cfg[5].v, kRoadShare = cfg[6].v;
    bool enabled = cfg[7].v != 0 && jobsOk;
    flatPay = cfg[8].v != 0;
    stackAll = cfg[9].v != 0;
    double kRoad = cfg[10].v, kOffroad = cfg[11].v, kBonus = cfg[12].v;

    storageMul = iniNum(L"capitalist_economy.ini", L"Storage", L"Multiplier", 10);
    cPoint = api->find_object("Class", "MTDeliveryPoint", "/Script/MotorTown");
    fHasAuth = api->find_object("Function", "HasAuthority", "Actor");
    uintptr_t sStore = api->find_object("ScriptStruct", "MTDeliveryStorageConfig", "/Script/MotorTown");
    uintptr_t sDem = api->find_object("ScriptStruct", "MTDeliveryDemandConfig", "/Script/MotorTown");
    if (cPoint) {
        pMax = off(cPoint, "MaxStorage"); pStore = off(cPoint, "StorageConfigs"); pDem = off(cPoint, "DemandConfigs");
        pDemDef = off(cPoint, "DefaultDemandConfigs"); pDemNet = off(cPoint, "Net_DemandConfigsOverride");
        pOv = off(cPoint, "Net_StorageConfigMaxStorageOverrides");
    }
    if (sStore) { sStoreMax = off(sStore, "MaxStorage"); sStoreSize = get<int>(sStore + L().struct_child_props + 8); }
    if (sDem) { sDemMax = off(sDem, "MaxStorage"); sDemSize = get<int>(sDem + L().struct_child_props + 8); }
    storageOn = storageMul != 1 && storageMul > 0 && cPoint && fHasAuth;
    cvarsOn = iniNum(L"capitalist_economy.ini", L"Cvars", L"Enabled", 1) != 0 && systemCDO && fRead && fHasAuth;
    if (cvarsOn) { sites = findCvars(); InterlockedExchange(&sitesReady, 1); MT_LOG("console variables: %zu found in the exe", sites.size()); }
    MT_LOG("console variables: %s", cvarsOn ? "on where this machine runs the world" : "off");
    MT_LOG("storage x%g%s: point max+%x configs+%x demand+%x/%x/%x overrides+%x | storage config %x bytes, max+%x | demand %x bytes, max+%x",
           storageMul, storageOn ? "" : " (off)", pMax, pStore, pDem, pDemDef, pDemNet, pOv, sStoreSize, sStoreMax, sDemSize, sDemMax);
    auto clampd = [](double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; };

    std::unordered_map<uintptr_t, int64_t> wrote;  // cargo -> base we wrote
    Priced priced; priced.load(gameDir() + L"plugins\\capitalist_economy_priced.txt");
    std::unordered_map<int, int> jobLogged;        // job id -> cargos it had when logged
    int dKey = off(delStruct, "CargoKey"), dNum = off(delStruct, "NumCargos"), dWeight = off(delStruct, "Weight"),
        dDemand = off(delStruct, "PaymentMultiplierByDemand"), dSupply = off(delStruct, "PaymentMultiplierBySupply"),
        dConfig = off(delStruct, "PaymentMultiplierByBalanceConfig"), dClimb = off(delStruct, "PathClimbHeight"), dPace = off(delStruct, "PathSpeedKPH"),
        dCargos = off(delStruct, "Server_Cargos");
    for (;;) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        Sleep(1000);
        static int storageTick;
        if ((storageOn || cvarsOn) && ++storageTick % 10 == 0 && api->game_thread_ready()) {
            std::vector<std::pair<int, uintptr_t>> found;
            for (int i = 0, n = api->num_objects(); i < n; i++) {
                uintptr_t o = api->object(i);
                if (o && !isCDO(o) && api->is_a(classOf(o), cPoint)) found.push_back({i, o});
            }
            { std::lock_guard<std::mutex> g(ptLock); points.swap(found); }
            api->run_on_game_thread(worldPass, nullptr);
        }
        if (!enabled) continue;
        static int sysAt = -1;  // the object walk is the costly part: only when the world changed
        uintptr_t sys = sysAt >= 0 ? api->object(sysAt) : 0;
        if (!sys || isCDO(sys) || classOf(sys) != sysCls) {
            sys = 0;
            for (int i = 0, n = api->num_objects(); i < n && !sys; i++) {
                uintptr_t o = api->object(i);
                if (o && !isCDO(o) && classOf(o) == sysCls) { sys = o; sysAt = i; }
            }
        }
        // Before the world too: what the game takes at load has to be changed by then.
        if (!sys || rows.empty()) loadRows();
        if (!sys) continue;
        std::unordered_map<int, float> road, pace;  // job id -> PathDistance, PathSpeedKPH
        struct Bonus { float config, demand, supply; }; std::unordered_map<int, Bonus> bonus;
        bool loaded = false;
        uintptr_t data = get<uintptr_t>(sys + oDeliveries); int num = get<int>(sys + oDeliveries + 8);
        for (int j = 0; j < num && j < 100000; j++)
        {
            uintptr_t d = data + (uintptr_t)j * dSize;
            int id = get<int>(d + dId), have = get<int>(d + dCargos + 8);
            loaded = loaded || have > 0;
            road[id] = get<float>(d + dPath);
            pace[id] = dPace >= 0 ? get<float>(d + dPace) : 0;
            bonus[id] = {get<float>(d + dConfig), get<float>(d + dDemand), get<float>(d + dSupply)};
            // What each open job is worth, for tuning pay against real numbers.
            auto seen = jobLogged.find(id);
            if (seen != jobLogged.end() && seen->second >= (have ? 1 : 0)) continue;
            jobLogged[id] = have ? 1 : 0;
            int64_t single = 0;
            if (have) single = get<int64_t>(get<uintptr_t>(get<uintptr_t>(d + dCargos)) + oOne);
            MT_LOG("job %s road %.0f kph %.0f climb %.0f units %d weight %.0f demand %.2f supply %.2f config %.2f unit pay %lld",
                   fname(d + dKey).c_str(), road[id], pace[id], get<float>(d + dClimb), get<int>(d + dNum), get<float>(d + dWeight),
                   get<float>(d + dDemand), get<float>(d + dSupply), get<float>(d + dConfig), single);
        }

        for (int i = 0, n = loaded ? api->num_objects() : 0; i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o)) continue;
            if (!api->is_a(classOf(o), cargo)) continue;
            int64_t pay[2], one[2]; double src[3], dst[3];
            if (!rd(o + oPay, pay, 16) || !rd(o + oOne, one, 16) || !rd(o + oSrc, src, 24) || !rd(o + oDst, dst, 24)) continue;
            auto it = wrote.find(o);
            if (it != wrote.end() && it->second == pay[0]) continue;  // still ours
            bool again = it != wrote.end();
            auto job = road.find(get<int>(o + oId));
            if (pay[0] <= 0 || job == road.end() || job->second <= 0) continue;  // not on a job: leave it
            uint32_t key = get<uint32_t>(o + oKey);
            auto ours = priced.one.find(Priced::id(name(key), src, dst, pay[0]));
            if (ours != priced.one.end()) {  // priced before the world was saved
                if (one[0] != ours->second) { int64_t v[2] = { ours->second, one[0] + one[1] - ours->second }; queueWrite(i, o, o + oOne, v, 16); }
                wrote[o] = pay[0];
                continue;
            }

            // paid distance = RoadShare of the road the game priced + the rest of
            // the full straight line between pickup and drop. The weights add up to
            // one, so with 0.5 this is plainly the average of the two distances. The
            // straight line is 3D -- dz is the climb, so a mountain haul is paid for it.
            double dx = dst[0]-src[0], dy = dst[1]-src[1], dz = dst[2]-src[2];
            double lineCm = sqrt(dx*dx + dy*dy + dz*dz);
            double r = lineCm / job->second;
            if (r > 20) r /= 100;  // PathDistance in metres rather than cm
            double fd = kRoadShare + (1.0 - kRoadShare) * r;
            // A slow route is off-road: it winds because the ground does, so it loses the
            // straight-line cut and earns a bonus, both by how slow it is. Speed is the game's own.
            double kph = pace[job->first], span = kRoad - kOffroad;
            double rough = kph > 0 && span > 0 ? clampd((kRoad - kph) / span, 0, 1) : 0;
            if (fd < 1) fd += (1 - fd) * rough;
            fd *= 1 + (kBonus - 1) * rough;

            // weight, size, fragility: nudge vanilla's rate toward a freight curve
            double kg = get<float>(o + oW);
            uintptr_t mesh = oMesh >= 0 ? get<uintptr_t>(o + oMesh) : 0;
            if (kg <= 0 && mesh && oBody >= 0 && oMass >= 0) kg = get<float>(mesh + oBody + oMass);
            double m3 = 0;
            uintptr_t sm2 = mesh && oStatic >= 0 ? get<uintptr_t>(mesh + oStatic) : 0;
            if (sm2 && oExt >= 0 && oBox >= 0) {
                double e[3];
                if (rd(sm2 + oExt + oBox, e, 24)) m3 = 8 * e[0] * e[1] * e[2] / 1e6;
            }
            double fn = 1;
            auto row = rows.find(key);
            if (row != rows.end() && row->second.perKm > 0 && (kg > 0 || m3 > 0)) {
                double t = kg / 1000; if (m3 * kDim / 1000 > t) t = m3 * kDim / 1000;
                double fair = kA * pow(t, kE) * (1 + row->second.fragile) * ((row->second.flags & 64) ? kOver : 1);
                fn = clampd(sqrt(fair / row->second.perKm), kNMin, kNMax);
            }

            double f = fd * fn;
            int64_t was = pay[0], wasOne = one[0];
            if (row != rows.end() && row->second.perKm > 0) {
                const Bonus& m = bonus[job->first]; const Row& w = row->second;
                was = mendPay(pay[0], gamePay(w.base, w.perKm, w.atMax, get<float>(o + oW), w.kgMin, w.kgMax, job->second / 100000, kph, m.config, m.demand, m.supply));
                if (was != pay[0]) { wasOne = llround((double)one[0] / pay[0] * was); MT_LOG("mended %s: %lld -> %lld", name(key).c_str(), pay[0], was); }
            }
            int64_t np = (int64_t)llround(was * f), no = (int64_t)llround(wasOne * f);
            int64_t outPay[2] = { np, pay[0] + pay[1] - np }, outOne[2] = { no, one[0] + one[1] - no };
            queueWrite(i, o, o + oPay, outPay, 16);
            queueWrite(i, o, o + oOne, outOne, 16);
            wrote[o] = np;
            priced.add(Priced::id(name(key), src, dst, np), no);
            MT_LOG("%s %-22s job %6d  line %6.2f km  road %7.0f  ratio %.2f  kph %.0f  distance x%.2f | %7.1f kg %6.2f m3 row %s  size x%.2f | pay %lld -> %lld",
                   again ? "REPRICED" : "priced", name(key).c_str(), job->first, lineCm / 100000.0, job->second, r, kph, fd,
                   kg, m3, row != rows.end() ? "yes" : "NO", fn, pay[0], np);
        }
        flushWrites();
    }
}

extern "C" __declspec(dllexport) int PluginInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(L"capitalist_economy.ini")) return 0;
    onServer = isDedicated();
    readCvarSettings();
    if (onServer) writeCvars();
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    income::start();
    if (iniNum(L"capitalist_economy.ini", L"Tow", L"Enabled", 1) != 0) tow::start();
    if (iniNum(L"capitalist_economy.ini", L"Town", L"Enabled", 1) != 0) CloseHandle(CreateThread(nullptr, 0, townThread, nullptr, 0, nullptr));
    return 0;
}
