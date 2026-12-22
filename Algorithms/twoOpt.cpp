#include <bits/stdc++.h>
#include <cassert>

using namespace std;

// 2-opt: local search for the travelling salesman problem.
// Remove two edges of the tour, reverse the part between them and keep the result if it is shorter.
// It stops at a local optimum: no single reversal helps, but the tour is not necessarily the shortest one.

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

double tourLength(const vector<vector<double>>& d, const vector<int>& tour){
    double length = d[tour.back()][tour[0]];
    for(size_t i = 1; i < tour.size(); i++) length += d[tour[i - 1]][tour[i]];
    return length;
}

// Greedy start: always go to the closest city that was not visited yet.
vector<int> nearestNeighbour(const vector<vector<double>>& d){
    int n = d.size();
    vector<int> tour(1, 0);
    vector<bool> visited(n);
    visited[0] = true;
    while((int)tour.size() < n){
        int next = -1;
        for(int j = 0; j < n; j++)
            if(!visited[j] && (next == -1 || d[tour.back()][j] < d[tour.back()][next])) next = j;
        visited[next] = true;
        tour.push_back(next);
    }
    return tour;
}

void twoOpt(const vector<vector<double>>& d, vector<int>& tour){
    int n = tour.size();
    bool improved = true;
    while(improved){
        improved = false;
        for(int i = 1; i < n - 1; i++)
            for(int j = i + 1; j < n; j++){
                int a = tour[i - 1], b = tour[i], c = tour[j], e = tour[(j + 1) % n];
                // Only two edges change, so the difference costs O(1) instead of O(n).
                if(d[a][c] + d[b][e] < d[a][b] + d[c][e] - 1e-9){
                    reverse(tour.begin() + i, tour.begin() + j + 1);
                    improved = true;
                }
            }
    }
}

int main(){
    vector<vector<double>> d = distances(cities());
    vector<int> tour = nearestNeighbour(d);
    double greedy = tourLength(d, tour);
    printf("Nearest neighbour: %.1f\n", greedy);

    twoOpt(d, tour);
    printf("After 2-opt: %.1f\n", tourLength(d, tour));

    assert(tourLength(d, tour) <= greedy);
    sort(tour.begin(), tour.end());
    for(int i = 0; i < 15; i++) assert(tour[i] == i);

    return 0;
}
