#include <bits/stdc++.h>
#include <cassert>

using namespace std;

// Simulated annealing, applied to the travelling salesman problem.
// It is a local search that sometimes accepts a worse tour: with probability exp(-loss / temperature).
// While hot it walks almost freely, as it cools it accepts fewer and fewer losses, at the end it only improves.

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

vector<int> simulatedAnnealing(const vector<vector<double>>& d, double hot, double cold, int steps){
    int n = d.size();
    mt19937 rng(1);
    uniform_real_distribution<double> unit(0, 1);

    vector<int> tour(n);
    iota(tour.begin(), tour.end(), 0);
    vector<int> best = tour;
    double length = tourLength(d, tour), bestLength = length;

    for(int step = 0; step < steps; step++){
        double temperature = hot * pow(cold / hot, (double)step / steps); // geometric cooling

        int i = 1 + rng() % (n - 1), j = 1 + rng() % (n - 1);
        if(i == j) continue;
        if(i > j) swap(i, j);

        int a = tour[i - 1], b = tour[i], c = tour[j], e = tour[(j + 1) % n];
        double change = d[a][c] + d[b][e] - d[a][b] - d[c][e]; // the same move as 2-opt

        if(change <= 0 || unit(rng) < exp(-change / temperature)){
            reverse(tour.begin() + i, tour.begin() + j + 1);
            length += change;
            if(length < bestLength){
                bestLength = length;
                best = tour;
            }
        }
    }
    return best;
}

int main(){
    vector<vector<double>> d = distances(cities());
    vector<int> tour = simulatedAnnealing(d, 500, 1, 200000);
    printf("Simulated annealing: %.1f\n", tourLength(d, tour));

    sort(tour.begin(), tour.end());
    for(int i = 0; i < 15; i++) assert(tour[i] == i);

    return 0;
}
