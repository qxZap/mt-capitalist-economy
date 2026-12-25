// The game's tow price function and what it uses, read out of its own code (0.7.21). Every place is checked before
// anything is changed; a game update that moves one of them turns the plugin off, not wrong.
#pragma once
#include <cstdint>
#include <cstring>

namespace fairtow {
static const char* const SIG = "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 E0 FC FF FF 48 81 EC 20 04 00 00";   // once in the exe
static const int HEAD = 20;   // whole instructions, none relative: copied to the trampoline
struct Site {
    uintptr_t world, balance, nav, nearest, gather, mass, release;   // functions
    uintptr_t basePtr, weightPtr, pathPtr, maxPtr, surface;          // the hidden settings (pointers to them; surface itself)
    int perKm, cargoArr, cargoKg, graph;
};
inline bool read(uintptr_t fn, Site& s) {
    auto is = [&](int at, const char* b, int n) { return memcmp((const void*)(fn + at), b, n) == 0; };
    auto rel = [&](int at) { int32_t d; memcpy(&d, (const void*)(fn + at), 4); return fn + at + 4 + d; };
    auto i32 = [&](int at) { int32_t d; memcpy(&d, (const void*)(fn + at), 4); return d; };
    if (!is(0x4f, "\x48\x8B\x05", 3) || !is(0x56, "\x4C\x63\x20", 3) || !is(0x59, "\xE8", 1) || !is(0x10d, "\xE8", 1) ||
        !is(0x176, "\xF3\x44\x0F\x10\xB0", 5) || !is(0x3f5, "\xF3\x44\x0F\x59\x05", 5) || !is(0x417, "\xE8", 1) || !is(0x4d4, "\xE8", 1) ||
        !is(0x660, "\xE8", 1) || !is(0x699, "\xE8", 1) || !is(0x6a5, "\xE8", 1) || !is(0x6c8, "\xF3\x0F\x10\x80", 4) ||
        !is(0x6ff, "\xE8", 1) || !is(0x704, "\x48\x8B\x05\x4D", 3) || !is(0x70b, "\x66\x0F\x6E\x00", 4) ||
        !is(0x779, "\x48\x8B\x05", 3) || !is(0x780, "\xF3\x0F\x59\x00", 4) || !is(0x859, "\x48\x8B\x05", 3) || !is(0x86b, "\xF3\x0F\x5D\x00", 4)) return false;
    s.basePtr = rel(0x52); s.world = rel(0x5a); s.balance = rel(0x10e); s.perKm = i32(0x17b); s.surface = rel(0x3fa);
    s.nav = rel(0x418); s.nearest = rel(0x4d5); s.gather = rel(0x661); s.mass = rel(0x69a); s.release = rel(0x700);
    s.weightPtr = rel(0x707); s.pathPtr = rel(0x77c); s.maxPtr = rel(0x85c); s.cargoKg = i32(0x6cc);
    const uintptr_t cargo = rel(0x6a6);   // lea rax, [rcx + the cargo array]; ret
    if (memcmp((const void*)cargo, "\x48\x8D\x81", 3) != 0 || *(const uint8_t*)(cargo + 7) != 0xC3) return false;
    memcpy(&s.cargoArr, (const void*)(cargo + 3), 4);
    s.graph = memcmp((const void*)(s.nearest + 0x4a), "\x48\x8B\x89", 3) == 0 ? *(const int*)(s.nearest + 0x4d) : 0;   // mov rcx, [nav + graph]; 0: straight lines
    return true;
}
}  // namespace fairtow
