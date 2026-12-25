// The price of a tow (fair_tow_prices.cpp). Pure arithmetic, checked by tools\fair_tow_test.cpp.
#pragma once
#include <algorithm>
#include <cmath>

namespace fairtow {
struct Rates { double calloutPerKm = 120, hookup = 200, winchPerMeter = 3, haulPerKm = 150, righting = 600, offroad = 2.5, multiplier = 1; };
struct Scene {
    double totalKg = 1500, baseKg = 1500;   // the whole rig with cargo / the vehicle alone
    double toRoadM = 0;                     // to where it is put down, when that is the nearest road; 0 for a garage tow
    double haulM = 0;                       // by road to the garage or police station; 0 for a road tow
    double haulRoughM = 0;                  // and how much more of that way is off-road
    double belowRoadM = 0;                  // how far it has to be lifted
    double stationM = 0;                    // by road from the nearest garage, where the truck comes from
    double stationRoughM = 0;               // and how much more of that way is off-road
    double upZ = 1, noseZ = 0;              // the roof's and the nose's direction, up = 1
};
struct Price { double truck, callout, hookup, winch, haul, righting, total; };

inline double heavy(double kg) { return std::max(0.4, std::pow(std::max(kg, 1.0) / 1500, 0.7)); }   // 1.5 t: 1, 10 t: 3.8, 40 t: 10

inline Price price(const Scene& s, const Rates& r) {
    Price p{};
    p.truck = heavy(s.totalKg);   // a heavier rig needs a bigger truck, and everything that truck does costs more
    p.callout = r.calloutPerKm * (s.stationM + s.stationRoughM * r.offroad) / 1000 * p.truck;
    p.hookup = r.hookup * p.truck;
    // The first metres are a rope's length; far from the road it grows faster than the distance.
    double lift = std::clamp(s.belowRoadM / 50, 0.0, 3.0);
    double slope = std::fabs(s.noseZ) * (s.noseZ < 0 ? 1.5 : 1.0);   // nose down: pulled out backwards, uphill
    p.winch = r.winchPerMeter * s.toRoadM * (1 + s.toRoadM / 1000) * (1 + lift + slope) * p.truck;
    p.haul = r.haulPerKm * (s.haulM + s.haulRoughM * r.offroad) / 1000 * p.truck;
    // Lying down: nothing up to about 30 degrees, half on its side, all of it on the roof.
    p.righting = r.righting * std::clamp((0.87 - s.upZ) / 1.74, 0.0, 1.0) * heavy(s.baseKg);
    p.total = std::clamp((p.callout + p.hookup + p.winch + p.haul + p.righting) * r.multiplier, 0.0, 1e9);
    return p;
}
}  // namespace fairtow
