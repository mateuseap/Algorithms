#include <bits/stdc++.h>
#include <cassert>

using namespace std;

// Beam search, applied to the travelling salesman problem.
// Build the tour city by city, but keep the best "width" partial tours at every step instead of only one.
// Width 1 is the greedy algorithm. Larger widths cost more time and usually, not always, give shorter tours.

// The 15 cities are the same in heldKarp.cpp, twoOpt.cpp, simulatedAnnealing.cpp and beamSearch.cpp,
// so the four programs can be compared.
vector<pair<double,double>> cities(){
    vector<pair<double,double>> c;
    unsigned int s = 13;
    auto next = [&]{ s = s * 1103515245u + 12345u; return (s >> 16) % 1000; };
    for(int i = 0; i < 15; i++){
        double x = next(), y = next();
        c.push_back({x, y});
    }
    return c;
}

vector<vector<double>> distances(const vector<pair<double,double>>& c){
    int n = c.size();
    vector<vector<double>> d(n, vector<double>(n));
    for(int i = 0; i < n; i++)
        for(int j = 0; j < n; j++)
            d[i][j] = hypot(c[i].first - c[j].first, c[i].second - c[j].second);
    return d;
}

struct State{
    double length;
    int visited, last;
    bool operator<(const State& o) const{ return length < o.length; }
};

double beamSearch(const vector<vector<double>>& d, int width){
    int n = d.size();
    vector<State> beam(1, State{0, 1, 0}); // every tour starts at city 0

    for(int step = 1; step < n; step++){
        // Two partial tours with the same visited cities and the same last city have the same future: keep the shorter.
        map<pair<int,int>, double> next;
        for(const State& s: beam)
            for(int j = 1; j < n; j++)
                if(!(s.visited >> j & 1)){
                    pair<int,int> key(s.visited | 1 << j, j);
                    double length = s.length + d[s.last][j];
                    auto it = next.find(key);
                    if(it == next.end() || length < it->second) next[key] = length;
                }

        beam.clear();
        for(const auto& e: next) beam.push_back(State{e.second, e.first.first, e.first.second});
        if((int)beam.size() > width){
            nth_element(beam.begin(), beam.begin() + width, beam.end());
            beam.resize(width);
        }
    }

    double answer = 1e18;
    for(const State& s: beam) answer = min(answer, s.length + d[s.last][0]);
    return answer;
}

int main(){
    vector<vector<double>> d = distances(cities());
    for(int width: {1, 10, 100, 1000, 10000})
        printf("Width %5d: %.1f\n", width, beamSearch(d, width));

    // Without a limit nothing is thrown away, so the answer is exact and no beam can beat it.
    double exact = beamSearch(d, INT_MAX);
    printf("No limit: %.1f\n", exact);
    for(int width: {1, 10, 100, 1000, 10000}) assert(beamSearch(d, width) >= exact - 1e-6);

    return 0;
}
