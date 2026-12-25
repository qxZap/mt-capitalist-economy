// Capitalist Economy: one multiplier on every kind of income (24 Dec 2026, the user: "65% of the current pay, from all
// sources whatsoever", and no console variables for it).
//
// The machine that runs the world hands money out in three places, and only there is it scaled:
//  - ClientGiveReward: every job's reward (cargo, passengers, taxi, ambulance, wrecker, police, fire, mail, escort..).
//  - ClientAddMoney / ClientAddMoneyAndExp / ClientAddMoneyByProfitShare: paid without a reward pop-up. These also carry
//    loans, sales, refunds and costs, so only the labels in kIncome are scaled.
//  - the company account (exe+0x5aa3fb0 on 0.7.21): what AI trucks, buses, taxis, ambulances and wreckers bring in.
// Experience is left alone. In single player a reward is paid out by a ClientAddMoney inside it: Paid keeps that one from
// being scaled twice. A guest on someone's server scales nothing (its controller has no authority).
// Self-check: cl /DCAPITALIST_INCOME_TEST /Tp plugins\capitalist_income.hpp
#pragma once
#include <cmath>
#include <cwchar>
#include <vector>
#include "../include/mt_plugin.hpp"

namespace income {
using namespace mt;

static volatile double rate = 0.65;
static int64_t scaled(int64_t v) { return llround(v * rate); }

// The amounts just scaled inside a reward, by who got them.
struct Paid {
    struct One { uintptr_t who; int64_t money; ULONGLONG at; };
    std::vector<One> list;
    void add(uintptr_t who, int64_t money, ULONGLONG now) { if (list.size() > 64) list.clear(); list.push_back({who, money, now}); }
    bool take(uintptr_t who, int64_t money, ULONGLONG now) {
        for (size_t i = 0; i < list.size();) if (now - list[i].at > 50) list.erase(list.begin() + i); else i++;
        for (size_t i = 0; i < list.size(); i++) if (list[i].who == who && list[i].money == money) { list.erase(list.begin() + i); return true; }
        return false;
    }
};
static bool isIncome(const wchar_t* label, int64_t money) {
    static const wchar_t* kIncome[] = {L"BusFareEarn", L"MailRouteStop", L"CargoManualLoading", L"CargoManualLoadingRevoked", L"Event"};
    for (auto k : kIncome) if (!wcscmp(label, k)) return true;
    return money > 0 && !wcscmp(label, L"Company_Contract");
}
static int64_t company(int64_t money, uint8_t type) { return money > 0 && type >= 1 && type <= 5 ? scaled(money) : money; }   // cargo, taxi, ambulance, bus, wrecker

// Code that calls company(amount, type) and goes on into the game's function with the amount it gives; every other argument
// stays. head: the function's first 16 bytes, whole instructions, none position dependent.
static const size_t HEAD = 16;
static uintptr_t stubFor(uintptr_t fn) {
    auto* t = (unsigned char*)VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return 0;
    // push rcx, rdx, r9; sub rsp,20h; mov rcx,r8; movzx edx,r9b; mov rax,company; call rax; add rsp,20h; pop r9, rdx, rcx; mov r8,rax
    unsigned char c[] = {0x51, 0x52, 0x41, 0x51, 0x48, 0x83, 0xEC, 0x20, 0x49, 0x8B, 0xC8, 0x41, 0x0F, 0xB6, 0xD1, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,
                         0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x20, 0x41, 0x59, 0x5A, 0x59, 0x4C, 0x8B, 0xC0};
    unsigned char jmp[14] = {0xFF, 0x25, 0, 0, 0, 0};
    const uintptr_t to = (uintptr_t)&company, back = fn + HEAD;
    memcpy(c + 17, &to, 8); memcpy(jmp + 6, &back, 8);
    memcpy(t, c, sizeof c); memcpy(t + sizeof c, (void*)fn, HEAD); memcpy(t + sizeof c + HEAD, jmp, 14);
    return (uintptr_t)t;
}

#ifdef CAPITALIST_INCOME_TEST
}
#undef NDEBUG
#include <cassert>
using namespace income;
int main() {
    assert(scaled(150000) == 97500 && scaled(-1000) == -650 && scaled(0) == 0);
    assert(isIncome(L"BusFareEarn", 5) && isIncome(L"CargoManualLoadingRevoked", -5) && isIncome(L"Company_Contract", 5));
    assert(!isIncome(L"Company_Contract", -5) && !isIncome(L"SellVehicle", 5) && !isIncome(L"Loan", 5) && !isIncome(L"ProfitShare", 5) && !isIncome(L"", 5));
    assert(company(1000, 1) == 650 && company(1000, 5) == 650 && company(1000, 0) == 1000 && company(1000, 6) == 1000 && company(-1000, 2) == -1000);
    Paid p; p.add(1, 650, 100); p.add(1, 650, 100);
    assert(!p.take(2, 650, 110) && !p.take(1, 651, 110) && p.take(1, 650, 110) && p.take(1, 650, 110) && !p.take(1, 650, 110));
    p.add(1, 650, 100); assert(!p.take(1, 650, 200));
    // The company function's own first 16 bytes, then: amount + second argument + fifth argument, returned.
    const unsigned char game[] = {0x44, 0x88, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55, 0x53, 0x41, 0x54, 0x41, 0x57,
                                  0x49, 0x8B, 0xC0, 0x48, 0x03, 0xC2, 0x48, 0x03, 0x44, 0x24, 0x48, 0x41, 0x5F, 0x41, 0x5C, 0x5B, 0x5D, 0xC3};
    auto* f = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(f, game, sizeof game);
    auto call = (int64_t (*)(int64_t, int64_t, int64_t, uint8_t, int64_t))stubFor((uintptr_t)f);
    assert(call(7, 20, 1000, 1, 3) == 673 && call(7, 20, 1000, 8, 3) == 1023 && call(7, 20, -1000, 1, 3) == -977);
    puts("ok"); return 0;
}
#else

static int oRole;
static uintptr_t fReward, fMoney, fMoneyExp, fShare;
static int oEntries, entrySize, entryMoney, oMoney, oMoneyLabel, oExpMoney, oExpLabel, oShareMoney;
static Paid paid;                                          // game thread only

static int onPay(uintptr_t pc, uintptr_t fn, void* parms, void*) {
    if (!pc || !parms || rate == 1 || get<uint8_t>(pc + oRole) != 3) return 0;   // ROLE_Authority: this machine runs the world
    const uintptr_t p = (uintptr_t)parms; const ULONGLONG now = GetTickCount64();
    if (fn == fReward) {
        const uintptr_t d = get<uintptr_t>(p + oEntries); const int n = get<int>(p + oEntries + 8);
        for (int i = 0; d && i < n && i < 64; i++) {
            const uintptr_t at = d + (uintptr_t)entrySize * i + entryMoney;
            const int64_t was = get<int64_t>(at), v = scaled(was);
            if (!was) continue;
            wr(at, &v, 8); paid.add(pc, v, now);
            MT_LOG("reward %lld -> %lld", (long long)was, (long long)v);
        }
        return 0;
    }
    int at = fn == fMoney ? oMoney : fn == fMoneyExp ? oExpMoney : fn == fShare ? oShareMoney : -1;
    if (at < 0) return 0;
    const int64_t was = get<int64_t>(p + at);
    if (!was) return 0;
    wchar_t label[64] = {0};
    if (fn != fShare) {
        const uintptr_t s = p + (fn == fMoney ? oMoneyLabel : oExpLabel); const int n = get<int>(s + 8);
        if (paid.take(pc, was, now)) return 0;             // the pay-out of a reward scaled a moment ago
        if (n < 2 || n > 64 || !rd(get<uintptr_t>(s), label, n * 2ull)) return 0;
        label[63] = 0;
        if (!isIncome(label, was)) return 0;
    }
    const int64_t v = scaled(was);
    wr(p + at, &v, 8);
    MT_LOG("%ls %lld -> %lld", fn == fShare ? L"profit share" : label, (long long)was, (long long)v);
    return 0;
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    auto fun = [](const char* n) { return api->find_object("Function", n, "MotorTownPlayerController"); };
    const uintptr_t cActor = api->find_object("Class", "Actor", "/Script/Engine"), sReward = api->find_object("ScriptStruct", "MTReward", "/Script/MotorTown"),
                    sEntry = api->find_object("ScriptStruct", "MTRewardEntry", "/Script/MotorTown");
    fReward = fun("ClientGiveReward"); fMoney = fun("ClientAddMoney"); fMoneyExp = fun("ClientAddMoneyAndExp"); fShare = fun("ClientAddMoneyByProfitShare");
    if (!cActor || !sReward || !sEntry || !fReward || !fMoney || !fMoneyExp || !fShare) { MT_LOG("overall pay OFF: the game's pay functions were not found (%d%d%d%d%d%d)", !!sReward, !!sEntry, !!fReward, !!fMoney, !!fMoneyExp, !!fShare); return 0; }
    oRole = off(cActor, "Role"); oEntries = off(sReward, "RewardEntries"); entryMoney = off(sEntry, "Money");   // the reward is the only argument
    entrySize = get<int>(sEntry + L().struct_child_props + 8);
    oMoney = off(fMoney, "Money"); oMoneyLabel = off(fMoney, "Context"); oExpMoney = off(fMoneyExp, "Money"); oExpLabel = off(fMoneyExp, "Context"); oShareMoney = off(fShare, "Money");
    if (oRole < 0 || oEntries < 0 || entryMoney < 0 || entrySize < entryMoney + 8 || oMoney < 0 || oMoneyLabel < 0 || oExpMoney < 0 || oExpLabel < 0 || oShareMoney < 0) {
        MT_LOG("overall pay OFF: the pay layout was not recognised (%x %x %x/%x | %x %x | %x %x | %x)", oRole, oEntries, entryMoney, entrySize, oMoney, oMoneyLabel, oExpMoney, oExpLabel, oShareMoney); return 0; }
    auto hits = find_sig("44 88 4C 24 20 4C 89 44 24 18 55 53 41 54 41 57 48 8D 6C 24 E1 48 81 EC A8 00 00 00 45 0F B6 F9");
    const uintptr_t stub = hits.size() == 1 ? stubFor(hits[0]) : 0;
    unsigned char jmp[14] = {0xFF, 0x25, 0, 0, 0, 0}; memcpy(jmp + 6, &stub, 8);
    const bool comp = stub && api->patch_bytes(hits[0], jmp, sizeof jmp) != 0;
    const char* names[] = {"ClientGiveReward", "ClientAddMoney", "ClientAddMoneyAndExp", "ClientAddMoneyByProfitShare"};
    bool on = false;
    for (int t = 0; !api->stopping(); Sleep(2000), t++) {
        if (!on && (on = api->watch_functions(names, 4, onPay, nullptr) != 0)) MT_LOG("overall pay x%g: jobs and payments on, companies %s", rate, comp ? "on" : "OFF (code not recognised)");
        const double r = iniNum(L"capitalist_economy.ini", L"Pay", L"OverallMultiplier", 0.65);   // read again while playing
        if (r != rate && r >= 0 && r <= 100) { rate = r; if (on) MT_LOG("overall pay now x%g", r); }
    }
    return 0;
}
static void start() { CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr)); }
}  // namespace income
#endif
