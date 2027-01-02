// Fair tow prices, part of Capitalist Economy (23 Dec 2026, the user; its own plugin until 24 Dec).
//
// Roadside service, tow to road / garage / police station: the price follows the situation instead of 1,000 + 1,000 per
// km. What counts: the weight of the vehicle and of the whole rig with cargo, how far it is from the road and how far
// below it, which way up it lies, how far the nearest garage is, where the truck comes from, and how far it is towed.
// Distances are along the road, with off-road kilometres dearer (24 Dec, the user). No upper limit.
//
// The game has one price function (exe+5c6eca0 on 0.7.21) for all of these. The player's own game calls it, shows the
// result and charges the same number, so this is the only place to change. It also applies the new-player discount, the
// police rate, coupons and the doubling for a tow that skips part of a delivery route: those are kept, by giving the
// function our price as its base fee with its other fees at zero for the length of the call.
// Nothing else is touched: no balance table, no saved value. Settings: [Tow] in capitalist_economy.ini.
#pragma once
#include <climits>
#include <cstring>
#include <map>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "fair_tow_price.hpp"
#include "fair_tow_route.hpp"
#include "fair_tow_site.hpp"

namespace tow {
using namespace mt;

typedef int64_t (*CostFn)(uintptr_t pc, uintptr_t veh, const double* dest, bool noTrailers, bool carried, bool* discounted, void* coupon, bool route);
typedef uintptr_t (*BalanceFn)(uintptr_t ctx);
struct Arr { uintptr_t d; int n, max; };
typedef void (*GatherFn)(uintptr_t veh, bool trailers, bool carried, Arr* out);
typedef float (*MassFn)(uintptr_t veh);
typedef void (*FreeFn)(uintptr_t p);
typedef uintptr_t (*OneFn)(uintptr_t);
struct Near { uint64_t a; float b; int pad; double at[3]; uint8_t rest[0x58]; };   // the game's result of a road search; its size there is 0x80
static_assert(sizeof(Near) == 0x80, "layout");
typedef bool (*NearestFn)(uintptr_t nav, const double* from, float most, int, Near* out, int);

static fairtow::Site site;
static fairtow::Rates rates;
static CostFn original;
static int oRoot = -1, oLoc = -1, oRot = -1;
static uintptr_t cGarage;
static std::vector<std::pair<uintptr_t, int>> garages;   // actor, its slot in the object table

static bool place(uintptr_t actor, double* loc, double* rot = nullptr) {
    uintptr_t c = get<uintptr_t>(actor + oRoot);         // a root component has no parent: relative is world
    return c && rd(c + oLoc, loc, 24) && (!rot || rd(c + oRot, rot, 24));
}
static double dist(const double* a, const double* b) { return std::sqrt((a[0]-b[0])*(a[0]-b[0]) + (a[1]-b[1])*(a[1]-b[1]) + (a[2]-b[2])*(a[2]-b[2])); }

// The garages; looked up again when there are none or one of them is gone. True: the list is a new one.
static bool findGarages() {
    bool stale = garages.empty();
    for (auto& g : garages) if (api->object(g.second) != g.first) stale = true;
    if (!stale) return false;
    garages.clear();
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (o && !isCDO(o) && api->is_a(classOf(o), cGarage)) garages.push_back({o, i});
    }
    return true;
}
static uintptr_t navOf(uintptr_t pc) { uintptr_t w = ((OneFn)site.world)(pc); return w ? ((OneFn)site.nav)(w) : 0; }

// The road map, copied out of the game once a world, and the searches done on it so far: the first tow to a place takes a
// search, every later one is a lookup. Everything starts over when the game's own map is another one.
static fairtow::Graph graph;
static uintptr_t graphAt; static int graphNodes;
static fairtow::Tree stations;                                  // to the nearest garage
static std::map<std::vector<double>, fairtow::Tree> ways;       // to one destination
static struct { size_t size = 0; int at = -1, flags = -1, links = -1, cm = -1; } lay;
static bool roadMap(uintptr_t pc) {
    if (!site.graph || lay.links < 0) return false;
    uintptr_t nav = navOf(pc), g = nav ? get<uintptr_t>(nav + site.graph) : 0, d = g ? get<uintptr_t>(g + 0x10) : 0;
    const int n = g ? get<int>(g + 0x18) : 0;
    if (!d || n < 2 || n > 2000000) return false;
    if (d == graphAt && n == graphNodes) return !graph.nodes.empty();
    graphAt = d; graphNodes = n; graph.clear(); stations = {}; ways.clear();
    std::vector<uint8_t> raw(n * lay.size);
    if (!rd(d, raw.data(), raw.size())) return false;
    graph.nodes.resize(n); graph.links.resize(n);
    std::vector<uint8_t> e;
    for (int i = 0; i < n; i++) {
        const uint8_t* p = &raw[i * lay.size]; uint32_t flags; Arr l;
        memcpy(graph.nodes[i].at, p + lay.at, 24); memcpy(&flags, p + lay.flags, 4); memcpy(&l, p + lay.links, 16);
        graph.nodes[i].rough = (flags & 0x80) != 0;             // the game's own mark for an off-road road
        e.resize(l.n > 0 && l.n <= 256 ? l.n * 16ull : 0);
        if (!e.empty() && !rd(l.d, e.data(), e.size())) { graph.clear(); return false; }
        for (size_t k = 0; k < e.size(); k += 16) {
            int to; float cm; memcpy(&to, &e[k], 4); memcpy(&cm, &e[k + lay.cm], 4);
            if (to < 0 || to >= n || !(cm >= 0 && cm < 1e8f)) { graph.clear(); MT_LOG("the road map does not read as expected: straight lines are used"); return false; }
            graph.join(i, to, cm);
        }
    }
    MT_LOG("road map: %d points", n);
    return true;
}
static fairtow::Way straight(double cm) { fairtow::Way w; w.paved = cm / 100 * 1.3; w.found = true; return w; }   // no road map: roads are not straight lines

static fairtow::Way fromStation(bool map, const double* at) {
    if (findGarages()) stations = {};
    std::vector<std::vector<double>> all; double best = -1, l[3];
    for (auto& g : garages) if (place(g.first, l)) { all.push_back({l[0], l[1], l[2]}); double k = dist(l, at); if (best < 0 || k < best) best = k; }
    if (map && !all.empty()) {
        if (stations.paved.empty()) stations.grow(graph, all);
        fairtow::Way w = stations.from(graph, at);
        if (w.found) return w;
    }
    return straight(best < 0 ? 230000 : best);                  // no garage found: an ordinary trip
}
static fairtow::Way to(bool map, const double* from, const double* dest) {
    if (map) {
        fairtow::Tree& t = ways[{dest[0], dest[1], dest[2]}];
        if (t.paved.empty()) { if (ways.size() > 64) { ways.clear(); return to(map, from, dest); } t.grow(graph, {{dest[0], dest[1], dest[2]}}); }
        fairtow::Way w = t.from(graph, from);
        if (w.found) return w;
    }
    return straight(dist(from, dest));
}
static float weigh(uintptr_t veh, bool trailers, bool carried) {   // the game's own sum: every vehicle of the rig and its cargo
    Arr a{}; float kg = 0;
    ((GatherFn)site.gather)(veh, trailers, carried, &a);
    for (int i = 0; i < a.n; i++) {
        uintptr_t v = get<uintptr_t>(a.d + 8ull * i);
        if (!v) continue;
        kg += ((MassFn)site.mass)(v);
        uintptr_t c = get<uintptr_t>(v + site.cargoArr); int n = get<int>(v + site.cargoArr + 8);
        for (int k = 0; k < n && k < 4096; k++) if (uintptr_t o = get<uintptr_t>(c + 8ull * k)) kg += get<float>(o + site.cargoKg) * 1000;
    }
    if (a.d) ((FreeFn)site.release)(a.d);
    return kg;
}

// Where the nearest road is, by the search the price function does itself (its result block is filled the same way first).
// The last answer is kept while the vehicle has not moved: the menu asks for several prices from the same spot.
static bool nearestRoad(uintptr_t pc, const double* from, double* at) {
    static double was[3], got[3]; static uintptr_t in;
    uintptr_t nav = navOf(pc);
    if (!nav) return false;
    if (in == nav && dist(was, from) < 50) { memcpy(at, got, 24); return true; }
    Near n{}; const int none = -1;
    n.b = -1; memcpy((char*)&n + 0x58, &none, 4); memcpy((char*)&n + 0x70, &none, 4); memcpy((char*)&n + 0x74, &n.b, 4);
    if (!((NearestFn)site.nearest)(nav, from, 3.40282e38f, 0, &n, 0)) return false;
    memcpy(at, n.at, 24);
    in = nav; memcpy(was, from, 24); memcpy(got, at, 24);
    return true;
}

static int64_t cost(uintptr_t pc, uintptr_t veh, const double* dest, bool noTrailers, bool carried, bool* discounted, void* coupon, bool route) {
    double at[3], rot[3];
    int* base = *(int**)site.basePtr; int* weight = *(int**)site.weightPtr;
    float *path = *(float**)site.pathPtr, *most = *(float**)site.maxPtr, *surface = (float*)site.surface;
    if (!veh || !dest || !base || !weight || !path || !most || !place(veh, at, rot)) return original(pc, veh, dest, noTrailers, carried, discounted, coupon, route);
    LARGE_INTEGER t0, t1, hz; QueryPerformanceFrequency(&hz); QueryPerformanceCounter(&t0);
    fairtow::Scene s;
    s.totalKg = weigh(veh, !noTrailers, carried); s.baseKg = ((MassFn)site.mass)(veh);
    const double cm = dist(at, dest);
    if (isBoatVehicle(veh)) {
        // Afloat it is towed, not winched. Its tug comes from where it is towed to: the nearest garage can be an inland one.
        s.haulM = s.stationM = straight(cm).paved;
    } else {
        double road[3];
        const bool found = nearestRoad(pc, at, road), map = roadMap(pc);
        const double off = found ? dist(at, road) / 100 : 0;
        if (!found) memcpy(road, at, 24);
        s.toRoadM = std::max(0.0, off - 10);                  // on the road is up to 10 m from its middle
        if (found) s.belowRoadM = (road[2] - at[2]) / 100;
        const fairtow::Way out = fromStation(map, road);
        s.stationM = out.paved; s.stationRoughM = out.rough;
        if (cm / 100 > off + 100) {                           // a road tow ends at the road, a garage tow goes on from there
            const fairtow::Way haul = to(map, road, dest);
            s.haulM = haul.paved; s.haulRoughM = haul.rough;
        }
    }
    QueryPerformanceCounter(&t1);
    const double deg = 3.14159265358979 / 180;
    s.upZ = std::cos(rot[0] * deg) * std::cos(rot[2] * deg); s.noseZ = std::sin(rot[0] * deg);
    const fairtow::Price p = fairtow::price(s, rates);

    uintptr_t bal = ((BalanceFn)site.balance)(pc);
    const double own = cm * (bal ? get<float>(bal + site.perKm) * 1e-5 : 0.01);   // the function still adds its distance fee: taken off here
    const int b0 = *base, w0 = *weight; const float p0 = *path, m0 = *most, s0 = *surface;
    *base = (int)std::lround(p.total - own); *weight = INT_MAX; *path = 0; *most = 1e12f; *surface = 0;
    const int64_t r = original(pc, veh, dest, noTrailers, carried, discounted, coupon, route);
    *base = b0; *weight = w0; *path = p0; *most = m0; *surface = s0;
    MT_LOG("%s: %.0f kg (alone %.0f), road %.0f m away and %.0f m up, haul %.0f m + %.0f off-road (straight %.0f), garage %.0f m + %.0f off-road, up %.2f nose %.2f, %.1f ms -> callout %.0f hookup %.0f winch %.0f haul %.0f righting %.0f = %.0f, charged %lld",
           objName(veh).c_str(), s.totalKg, s.baseKg, s.toRoadM, s.belowRoadM, s.haulM, s.haulRoughM, cm / 100, s.stationM, s.stationRoughM, s.upZ, s.noseZ, (t1.QuadPart - t0.QuadPart) * 1000.0 / hz.QuadPart,
           p.callout, p.hookup, p.winch, p.haul, p.righting, p.total, (long long)r);
    return r;
}

static bool detour() {
    auto hits = find_sig(fairtow::SIG);
    if (hits.size() != 1 || !fairtow::read(hits[0], site)) { MT_LOG("the game's tow price code was not recognised (%zu matches): the game's own prices stay", hits.size()); return false; }
    auto* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return false;
    unsigned char jmp[14] = {0xFF, 0x25, 0, 0, 0, 0};
    const uintptr_t fn = hits[0], back = fn + fairtow::HEAD, mine = (uintptr_t)&cost;
    memcpy(t, (void*)fn, fairtow::HEAD); memcpy(jmp + 6, &back, 8); memcpy(t + fairtow::HEAD, jmp, 14);
    original = (CostFn)t;
    memcpy(jmp + 6, &mine, 8);
    return api->patch_bytes(fn, jmp, sizeof jmp) != 0;
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    uintptr_t cActor = api->find_object("Class", "Actor", "/Script/Engine"), cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
    cGarage = api->find_object("Class", "MTGarageActor", "/Script/MotorTown");
    if (cActor) oRoot = off(cActor, "RootComponent");
    if (cScene) { oLoc = off(cScene, "RelativeLocation"); oRot = off(cScene, "RelativeRotation"); }
    if (oRoot < 0 || oLoc < 0 || oRot < 0 || !cGarage) { MT_LOG("engine names not found: the game's own prices stay"); return 0; }
    uintptr_t cNode = api->find_object("ScriptStruct", "MTRoadGraphNode", "/Script/MotorTown"), cEdge = api->find_object("ScriptStruct", "MTRoadGraphNodeEdge", "/Script/MotorTown");
    if (cNode && cEdge && off(cEdge, "NodeIndex") == 0 && off(cEdge, "Flags") == 12) {   // 16 bytes a link
        lay.size = 0xb0; lay.at = off(cNode, "AbsoluteLocation"); lay.flags = off(cNode, "Flags"); lay.cm = off(cEdge, "Distance"); lay.links = off(cNode, "Edges");
        if (off(cNode, "RightSideShoulderDrop") != 0xa8 || lay.at < 0 || lay.flags < 0 || lay.cm < 0) lay.links = -1;
    }
    const bool on = detour();   // not inside MT_LOG: with logging off its arguments are not run
    MT_LOG("fair tow prices %s", on ? "on" : "OFF");
    if (lay.links < 0 || !site.graph) MT_LOG("the road map was not recognised: straight lines are used");   // after detour(): it finds site.graph
    return 0;
}

static void start() {
    auto rate = [](const wchar_t* k, double& v) { double r = iniNum(L"capitalist_economy.ini", L"Tow", k, v); if (r >= 0) v = r; };
    rate(L"PriceMultiplier", rates.multiplier); rate(L"CalloutPerKm", rates.calloutPerKm); rate(L"Hookup", rates.hookup);
    rate(L"WinchPerMeter", rates.winchPerMeter); rate(L"HaulPerKm", rates.haulPerKm); rate(L"Righting", rates.righting);
    rate(L"OffroadMultiplier", rates.offroad);
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
}
}  // namespace tow
