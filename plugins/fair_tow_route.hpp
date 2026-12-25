// How far it is by road (fair_tow_prices.cpp): a search over a copy of the game's own GPS road graph. No game calls, so
// it is checked outside the game by tools\fair_tow_test.cpp.
#pragma once
#include <cmath>
#include <cstdint>
#include <functional>
#include <queue>
#include <vector>

namespace fairtow {
struct Way { double paved = 0, rough = 0; bool found = false; };   // metres
struct Graph {
    struct Node { double at[3]; bool rough; };
    struct Link { int to; float cm; };
    std::vector<Node> nodes;
    std::vector<std::vector<Link>> links;   // both ways: what counts is the length of the road, not its lanes
    void clear() { nodes.clear(); links.clear(); }
    void join(int a, int b, float cm) { links[a].push_back({b, cm}); links[b].push_back({a, cm}); }
};
// From every point of the graph to the nearest of some places. Searched once; after that an answer is a lookup.
struct Tree {
    std::vector<float> paved, rough;   // cm; paved < 0: no road leads there
    static double apart(const double* a, const double* b) { return std::sqrt((a[0]-b[0])*(a[0]-b[0]) + (a[1]-b[1])*(a[1]-b[1]) + (a[2]-b[2])*(a[2]-b[2])); }
    static int nearest(const Graph& g, const double* at, const Tree* reach, double& cm) {
        int best = -1; cm = 1e30;
        for (int i = 0; i < (int)g.nodes.size(); i++) {
            if (reach ? reach->paved[i] < 0 : g.links[i].empty()) continue;
            const double k = apart(g.nodes[i].at, at);
            if (k < cm) { cm = k; best = i; }
        }
        return best;
    }
    // A truck takes the better road when it can: a rough metre counts as two in choosing the way.
    void grow(const Graph& g, const std::vector<std::vector<double>>& places) {
        const size_t n = g.nodes.size();
        std::vector<double> cost(n, 1e30);
        paved.assign(n, -1); rough.assign(n, 0);
        typedef std::pair<double, int> At;
        std::priority_queue<At, std::vector<At>, std::greater<At>> q;
        for (auto& p : places) {
            double cm; const int i = nearest(g, p.data(), nullptr, cm);
            if (i >= 0 && cm < cost[i]) { cost[i] = cm; paved[i] = (float)cm; q.push({cm, i}); }
        }
        while (!q.empty()) {
            const At t = q.top(); q.pop();
            if (t.first > cost[t.second]) continue;
            for (auto& l : g.links[t.second]) {
                const bool r = g.nodes[t.second].rough && g.nodes[l.to].rough;
                const double c = t.first + l.cm * (r ? 2 : 1);
                if (c >= cost[l.to]) continue;
                cost[l.to] = c; paved[l.to] = paved[t.second] + (r ? 0 : l.cm); rough[l.to] = rough[t.second] + (r ? l.cm : 0);
                q.push({c, l.to});
            }
        }
    }
    Way from(const Graph& g, const double* at) const {
        Way w; double cm;
        if (paved.size() != g.nodes.size()) return w;
        const int i = nearest(g, at, this, cm);
        if (i < 0 || cm > 100000) return w;   // over 1 km from any road that leads there: not known
        w.paved = (paved[i] + cm) / 100; w.rough = rough[i] / 100; w.found = true;
        return w;
    }
};
}  // namespace fairtow
