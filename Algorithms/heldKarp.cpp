#include <bits/stdc++.h>
#include <cassert>

using namespace std;

// Held-Karp: exact solution of the travelling salesman problem, O(2^n * n^2) time and O(2^n * n) memory.
// Trying every tour costs (n - 1)!. Held-Karp only remembers, for each set of visited cities and each last city,
// the shortest way to get there, because the order used inside the set does not matter for what comes next.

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

double heldKarp(const vector<vector<double>>& d){
    int n = d.size();
    vector<vector<double>> best(1 << n, vector<double>(n, 1e18)); // best[set][last]
    best[1][0] = 0; // every tour starts at city 0

    for(int set = 1; set < (1 << n); set += 2)
        for(int last = 0; last < n; last++){
            if(best[set][last] >= 1e18) continue;
            for(int next = 1; next < n; next++)
                if(!(set >> next & 1)){
                    double& b = best[set | 1 << next][next];
                    b = min(b, best[set][last] + d[last][next]);
                }
        }

    double answer = 1e18;
    for(int last = 1; last < n; last++)
        answer = min(answer, best[(1 << n) - 1][last] + d[last][0]);
    return answer;
}

double bruteForce(const vector<vector<double>>& d){
    int n = d.size();
    vector<int> tour(n);
    iota(tour.begin(), tour.end(), 0);
    double answer = 1e18;
    do{
        double length = d[tour[n - 1]][tour[0]];
        for(int i = 1; i < n; i++) length += d[tour[i - 1]][tour[i]];
        answer = min(answer, length);
    }while(next_permutation(tour.begin() + 1, tour.end()));
    return answer;
}

int main(){
    vector<pair<double,double>> c = cities();
    printf("Shortest tour: %.1f\n", heldKarp(distances(c)));

    c.resize(8); // small enough to try every tour and check the answer
    vector<vector<double>> d = distances(c);
    assert(fabs(heldKarp(d) - bruteForce(d)) < 1e-6);

    return 0;
}
