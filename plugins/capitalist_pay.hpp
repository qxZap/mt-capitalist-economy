// The prices Capitalist Economy has set, kept in plugins\capitalist_economy_priced.txt. Since 0.7.21 the game saves a
// waiting cargo with its price, so after a load the plugin met its own price, took it for the game's and priced it again:
// a 2658 pallet was 24.9 million after 17 loads (2026-12-22). A price in this list is the plugin's and stays.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

struct Priced {
    std::unordered_map<std::string, int64_t> one;  // cargo + route + price -> the single price written with it
    std::wstring path;
    static std::string id(const std::string& cargo, const double* src, const double* dst, int64_t pay) {
        char b[256];
        sprintf_s(b, "%.80s %lld %lld %lld %lld %lld", cargo.c_str(), llround(src[0] / 100), llround(src[1] / 100), llround(dst[0] / 100), llround(dst[1] / 100), (long long)pay);
        return b;
    }
    void load(const std::wstring& file) {
        path = file;
        std::vector<std::string> lines;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"r") || !f) return;
        char b[512];
        while (fgets(b, sizeof b, f)) {
            std::string s = b;
            size_t at = s.rfind('|');
            if (at == std::string::npos || s.back() != '\n') continue;  // a line cut short
            one[s.substr(0, at)] = _strtoi64(s.c_str() + at + 1, nullptr, 10);
            lines.push_back(s);
        }
        fclose(f);
        // shortcut: the oldest go once the file is long; a cargo older than 50,000 prices would be priced again
        if (lines.size() < 100000 || _wfopen_s(&f, path.c_str(), L"w") || !f) return;
        for (size_t i = lines.size() - 50000; i < lines.size(); i++) fputs(lines[i].c_str(), f);
        fclose(f);
    }
    void add(const std::string& k, int64_t single) {
        if (!one.emplace(k, single).second) return;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"a") || !f) return;
        fprintf(f, "%s|%lld\n", k.c_str(), (long long)single);
        fclose(f);
    }
};

// The game's own pay for a job, within about 10 % (fitted on 0.7.21's first prices).
static double gamePay(double base, double perKm, double atMaxWeight, double kg, double kgMin, double kgMax, double km, double kph, double config, double demand, double supply) {
    double w = kgMax > kgMin ? (kg - kgMin) / (kgMax - kgMin) : 0;
    w = w < 0 ? 0 : w > 1 ? 1 : w;
    return (base + perKm * km * (1 + (atMaxWeight - 1) * w) * (kph > 0 ? 70 / kph : 1)) * config * (1 + demand + supply);
}
// A price the plugin does not know as its own: when it is nowhere near the game's (stacked by an earlier version), the
// game's figure takes its place.
static int64_t mendPay(int64_t pay, double fair) { return fair >= 1 && (pay > fair * 3 || pay < fair / 3) ? llround(fair) : pay; }
