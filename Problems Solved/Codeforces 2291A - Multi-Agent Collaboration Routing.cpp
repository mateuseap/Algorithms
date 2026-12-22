//Question link: https://codeforces.com/contest/2291/problem/A

/*
	ICPC 2026 Online Challenge 2 powered by Huawei, problem A. Heuristic contest: there is no known exact solution
	for the limits (500 agents, 5 seconds), the score is how good the answer is.
	Score of this file: 912.777 on the 25 preliminary tests (final tests pending on 2026-12-22).

	Order N agents. Consecutive agents give a gain and a risk, the token cost of an agent depends on what ran before it,
	some agents must run before others, each one has a window of allowed positions, and the total cost has a budget.

	How it works:
	1. Build a valid route (repair, budget recovery, exact DP for the tight cases).
	2. Simulated annealing with 3-opt style moves that keep the direction of the route. The proposals come from
	   candidate lists priced with Sinkhorn, and a SIMD kernel tests 8 cut points at once.
	3. Hold the temperature and collect about 100 good, different routes. Count how often each agent is in each position.
	4. Beam search over positions, 4 passes, guided by those counts: a partial route is worth what it has earned
	   plus what the samples say about its future.
	5. Cold annealing and descent from the best route. Inputs with sparse gains skip steps 3 and 4.

	Small versions of the ideas are in this repository: Algorithms/heldKarp.cpp, Algorithms/twoOpt.cpp,
	Algorithms/simulatedAnnealing.cpp and Algorithms/beamSearch.cpp.

	Use of AI: this code was written almost entirely by AI coding agents (Claude Code) under my direction.
	I set the goals, chose what to try and what to submit, and submitted by hand. It is not hand-written contest code.
*/

#pragma GCC optimize("O3,unroll-loops")
// C++17 or newer, x86-64 with SSE4.1. Indices start at 1, node 0 is a sentinel at both open ends.
// Gain, risk and Q are integers in thousandths.
#include <smmintrin.h>
#include <cstring>
#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <utility>
#include <numeric>
#include <vector>
// After the headers: GCC 13/14 in C++20 refuses to inline library destructors compiled for another target.
#pragma GCC target("sse4.1")
using namespace std;
using ll = long long;
using Clock = chrono::steady_clock;
constexpr int K = 502;
// The judge limits CPU time, and a loaded judge can deschedule us, so phases run on
// process CPU time. WALL_CAP bounds real time in case the judge stays loaded.
constexpr double END_TIME = 4.75;
constexpr double WALL_CAP = 6.5;
constexpr ll INF = (1LL << 60);
Clock::time_point started;
#ifdef _WIN32
#ifndef _WINDOWS_
extern "C" __declspec(dllimport) int __stdcall GetProcessTimes(void*,unsigned long long*,unsigned long long*,unsigned long long*,unsigned long long*);
inline double cpuNow() {
    unsigned long long a=0,b=0,k=0,u=0;
    return GetProcessTimes((void*)-1,&a,&b,&k,&u) ? double(k+u)*1e-7 : -1.0;
}
#else
inline double cpuNow() {
    FILETIME a,b,k,u;
    if(!GetProcessTimes(GetCurrentProcess(),&a,&b,&k,&u)) return -1.0;
    unsigned long long x=((unsigned long long)k.dwHighDateTime<<32)|k.dwLowDateTime,y=((unsigned long long)u.dwHighDateTime<<32)|u.dwLowDateTime;
    return double(x+y)*1e-7;
}
#endif
#else
inline double cpuNow() {
    timespec t;
    return clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t) ? -1.0 : double(t.tv_sec)+1e-9*double(t.tv_nsec);
}
#endif
double cpuLag=0,nextSync=0,lastElapsed=0;
// Progress in CPU seconds (wall minus off-CPU lag; the lag is refreshed every 2 ms and a
// stale lag only overestimates progress), reaching END_TIME no later than WALL_CAP wall.
inline double elapsed() {
    double w=chrono::duration<double>(Clock::now() - started).count();
    if(w>=nextSync) {
        nextSync=w+0.002;
        double c=cpuNow();
        if(c>=0 && c<=w+0.05) cpuLag=max(cpuLag,w-c);
    }
    double e=max(w-cpuLag,w*(END_TIME/WALL_CAP));
    if(e<lastElapsed) e=lastElapsed;
    return lastElapsed=e;
}
struct Reader {
    unsigned char data[65536];
    size_t at=0, size=0;
    inline int get() {
        if (at==size) {
            size=fread(data,1,sizeof data,stdin);
            at=0;
            if (!size) return -1;
        }
        return data[at++];
    }
    inline int token() {
        int c=get();
        while (c>=0 && c<=32) c=get();
        return c;
    }
    ll integer() {
        int c=token();
        ll v=0;
        while (c>32) { v=v*10+c-'0'; c=get(); }
        return v;
    }
    int milli() {
        int c=token(), v=0;
        while (c>='0' && c<='9') { v=v*10+c-'0'; c=get(); }
        int scale=1000;
        if (c=='.') {
            for(c=get();c>32;c=get()) { v=v*10+c-'0'; scale/=10; }
        }
        return v*scale;
    }
} input;

uint32_t seed=0x3512a9d7u;
inline uint32_t random32() {
    seed^=seed<<13; seed^=seed>>17; seed^=seed<<5;
    return seed;
}
inline int rnd(int m) { return int((uint64_t(random32())*uint32_t(m))>>32); }
inline double unit() { return (random32()+0.5)*(1.0/4294967296.0); }

struct Edge { int g,r; };
int n,L0,Q,O[K],P[K],W[K],origL[K],origH[K],lo[K],hi[K];
ll B;
double invB;
Edge edge[K][K];
vector<int> pre[K],suc[K];
bitset<K> reach[K];
using Order = array<int,K>;
struct Value { ll c=0; int g=0,r=0; };
// Extra cost weight used only for acceptance in the first two cooling phases
// (n >= 150): cheaper routes leave budget for high-gain arcs later. The pool
// always ranks routes by the true objective.
double biasB=0;
constexpr double CB=0.5; constexpr int CBN=150,CBPH=2;
inline double objective(int g,int r,ll c) {
    int z=Q+g;
    // All routes with Q+G=0 tie at zero (except U=0, a singleton).
    if (!z) return n==1 ? -double(c)*invB : -1e100;
    return log(double(z))-double(c)*invB-0.000002*r;
}
void readData() {
    n=int(input.integer()); L0=int(input.integer()); B=input.integer();
    invB=1.0/double(B);
    for(int x=1;x<=n;x++) {
        Q+=input.milli();
        O[x]=int(input.integer()); P[x]=int(input.integer()); W[x]=int(input.integer());
    }
    for(int i=1;i<=n;i++) for(int j=1;j<=n;j++) edge[i][j].g=input.milli();
    for(int i=1;i<=n;i++) for(int j=1;j<=n;j++) edge[i][j].r=input.milli();
    int m=int(input.integer());
    while(m--) {
        int u=int(input.integer()),v=int(input.integer());
        pre[v].push_back(u); suc[u].push_back(v);
    }
    for(int i=1;i<=n;i++) {
        origL[i]=lo[i]=int(input.integer());
        origH[i]=hi[i]=int(input.integer());
    }
}

// Always recompute from the original input. No trust in cached costs or positions.
bool check(const Order& a,Value& v,bool requireBudget=true) {
    int pos[K]={};
    v=Value{};
    ll tokens=L0;
    for(int i=1;i<=n;i++) {
        int x=a[i];
        if (x<1 || x>n || pos[x] || i<origL[x] || i>origH[x]) return false;
        pos[x]=i;
        v.c+=tokens*P[x]+ll(O[x])*W[x];
        tokens+=O[x];
        if (i>1) { Edge e=edge[a[i-1]][x]; v.g+=e.g; v.r+=e.r; }
    }
    for(int x=1;x<=n;x++) for(int y:suc[x]) if(pos[x]>=pos[y]) return false;
    return !requireBudget || v.c<=B;
}
struct Archive {
    Order best{},safe{},cheap{};
    ll minCost=INF;
    double score=-1e200;
    bool have=false;
    void offer(const Order& a) {
        Value v;
        if(!check(a,v,false)) return;
        if(v.c<minCost) { cheap=a; minCost=v.c; }
        if(v.c>B) return;
        double s=objective(v.g,v.r,v.c);
        if(!have) safe=a; // independent, immutable recovery copy
        if(!have || s>score) { best=a; score=s; }
        have=true;
    }
    const Order* answer() const {
        Value v;
        if(have && check(best,v)) return &best;
        if(have && check(safe,v)) return &safe;
        if(minCost<=B && check(cheap,v)) return &cheap;
        return nullptr;
    }
} pool;

// Lower bound = constants + cheapest orientation of each pair, except forced pairs.
// pen[x][y] is the extra cost of ordering x before y for a free pair.
int pen[K][K],rankOf[K],degree[2][K],releaseAt[2][K],due[2][K];
ll lowerBound,firstLoss[2][K];
int freeJobs;
bool anyGain=false;
void prepare() {
    int d[K]={};
    vector<int> topo;
    for(int i=1;i<=n;i++) {
        d[i]=int(pre[i].size());
        if(!d[i]) topo.push_back(i);
    }
    for(int j=0;j<n;j++) {
        int u=topo[j];
        for(int v:suc[u]) if(--d[v]==0) topo.push_back(v);
    }
    for(int j=n-1;j>=0;j--) {
        int u=topo[j];
        for(int v:suc[u]) { reach[u].set(v); reach[u]|=reach[v]; }
    }
    // Count distinct ancestors with their releases, and descendants with
    // their deadlines. This also implies strict monotonicity on every arc.
    for(int u:topo) {
        int cnt[K]={},t=0;
        for(int x=1;x<=n;x++) if(reach[x][u]) ++cnt[lo[x]];
        for(int i=1;i<=n;i++) if(cnt[i]) t=max(t,i-1)+cnt[i];
        lo[u]=max(lo[u],t+1);
    }
    for(int j=n-1;j>=0;j--) {
        int u=topo[j],cnt[K]={},t=n+1;
        for(int x=1;x<=n;x++) if(reach[u][x]) ++cnt[hi[x]];
        for(int i=n;i>=1;i--) if(cnt[i]) t=min(t,i+1)-cnt[i];
        hi[u]=min(hi[u],t-1);
    }
    vector<int> ids(n); iota(ids.begin(),ids.end(),1);
    sort(ids.begin(),ids.end(),[](int x,int y){
        ll a=ll(O[x])*P[y],b=ll(O[y])*P[x];
        return a==b ? x<y : a<b;
    });
    for(int i=0;i<n;i++) rankOf[ids[i]]=i;
    for(int x=1;x<=n;x++) {
        freeJobs+=(lo[x]<hi[x]);
        degree[0][x]=int(pre[x].size()); degree[1][x]=int(suc[x].size());
        releaseAt[0][x]=lo[x]; due[0][x]=hi[x];
        releaseAt[1][x]=n+1-hi[x]; due[1][x]=n+1-lo[x];
        lowerBound+=ll(L0)*P[x]+ll(O[x])*W[x];
        for(int y=1;y<x;y++) {
            ll a=ll(O[x])*P[y],b=ll(O[y])*P[x];
            if(reach[x][y] || hi[x]<=lo[y]) lowerBound+=a;
            else if(reach[y][x] || hi[y]<=lo[x]) lowerBound+=b;
            else {
                lowerBound+=min(a,b);
                pen[x][y]=int(max(0LL,a-b)); pen[y][x]=int(max(0LL,b-a));
            }
        }
    }
    for(int x=1;x<=n;x++) for(int y=1;y<=n;y++) {
        if(edge[x][y].g) anyGain=true;
        firstLoss[0][x]+=pen[x][y]; firstLoss[1][x]+=pen[y][x];
    }
}

// At position t a ready job may use the slot iff its deadline does not
// exceed the first saturated prefix. The suffix remains matchable. EDF
// on that suffix automatically respects precedence after tightening.
int cutoff(int t,const int* hist) {
    int count=0;
    for(int j=t;j<=n;j++) {
        count+=hist[j];
        if(count>=j-t+1) return j;
    }
    return n;
}
template<class Timer=double(*)()>
bool construct(Order& dest,int reverse,int mode,double until,Timer now=elapsed) {
    Order a{};
    int d[K],hist[K]={};
    ll loss[K];
    const int *r=releaseAt[reverse],*h=due[reverse];
    for(int x=1;x<=n;x++) {
        d[x]=degree[reverse][x]; ++hist[h[x]]; loss[x]=firstLoss[reverse][x];
    }
    const double noise=mode>=3 ? 0.015+0.32*unit()*unit() : 0;
    const double deadlineWeight=mode>=3 ? 0.32*unit() : 0;
    const double unlockWeight=mode>=3 ? unit()*0.40 : 0;
    for(int t=1;t<=n;t++) {
        if((t&7)==1 && now()>=until) return false;
        int limit=cutoff(t,hist),best=0;
        double key=1e100;
        for(int x=1;x<=n;x++) {
            if(d[x] || r[x]>t || h[x]<t || h[x]>limit) continue;
            int rk=reverse ? n-1-rankOf[x] : rankOf[x];
            double z;
            if(mode==0) z=rk;
            else if(mode==1) z=h[x]*(n+1)+rk;
            else if(mode==2) z=double(loss[x])+rk*1e-4;
            else {
                double priority=rk;
                const vector<int>& adj=reverse ? pre[x] : suc[x];
                for(int y:adj) if(d[y]==1 && r[y]<=t+2) {
                    int ry=reverse ? n-1-rankOf[y] : rankOf[y];
                    priority-=unlockWeight*max(0,rk-ry);
                }
                z=priority+deadlineWeight*(h[x]-t)+n*noise*unit();
            }
            if(z<key) key=z,best=x;
        }
        if(!best) return false;
        a[reverse ? n+1-t : t]=best;
        d[best]=-1;
        --hist[h[best]];
        for(int v:(reverse ? pre[best] : suc[best])) --d[v];
        if(mode==2) for(int y=1;y<=n;y++)
            loss[y]-=reverse ? pen[best][y] : pen[y][best];
    }
    dest=a;
    return true;
}

// Exact enumeration on very small instances; never commits a partial prefix.
void tiny(int t,Order& a,int* d,ll tokens,ll cost) {
    if(t>n) { pool.offer(a); return; }
    if(t<=4 && elapsed()>=END_TIME) return;
    for(int x=1;x<=n;x++) if(!d[x] && lo[x]<=t && t<=hi[x]) {
        ll c=cost+tokens*P[x]+ll(O[x])*W[x];
        if(c>B) continue;
        a[t]=x; d[x]=-1;
        for(int v:suc[x]) --d[v];
        tiny(t+1,a,d,tokens+O[x],c);
        for(int v:suc[x]) ++d[v];
        d[x]=0;
    }
}

// [i..j] [j+1..k-1] [k..l] = X M Y  ->  Y M X, no reversals.
// With M empty, this is a rotation. X or Y may be a single job.
struct Move { int i,j,k,l; };
inline Move relocate(int p,int q) {
    return p<q ? Move{p,p,p+1,q} : Move{q,p-1,p,p};
}
inline Move exchange(int p,int q) { return {p,p,q,q}; }
struct Route {
    Order a{},pos{},po{},pp{};
    Value v;
    void rebuild(int i,int l) {
        for(int t=i;t<=l;t++) {
            int x=a[t]; pos[x]=t;
            po[t]=po[t-1]+O[x]; pp[t]=pp[t-1]+P[x];
        }
    }
    void load(const Order& z) {
        a=z;
        check(a,v,false); // internal input from a complete, structural schedule
        rebuild(1,n);
    }
    inline ll deltaCost(Move m) const {
        int ox=po[m.j]-po[m.i-1],px=pp[m.j]-pp[m.i-1];
        int oy=po[m.l]-po[m.k-1],py=pp[m.l]-pp[m.k-1];
        ll delta=ll(oy)*px-ll(ox)*py;
        if(m.j+1<m.k) {
            int om=po[m.k-1]-po[m.j],pm=pp[m.k-1]-pp[m.j];
            delta+=ll(om)*(px-py)+ll(pm)*(oy-ox);
        }
        return delta;
    }
    inline Edge deltaEdges(Move m) const {
        int u=a[m.i-1],x=a[m.i],b=a[m.j],y=a[m.k],d=a[m.l],w=a[m.l+1];
        Edge add1=edge[u][y],add2=edge[b][w],sub1=edge[u][x],sub2=edge[d][w];
        int g=add1.g+add2.g-sub1.g-sub2.g;
        int r=add1.r+add2.r-sub1.r-sub2.r;
        if(m.j+1==m.k) {
            Edge add=edge[d][x],sub=edge[b][y];
            g+=add.g-sub.g; r+=add.r-sub.r;
        } else {
            int f=a[m.j+1],z=a[m.k-1];
            Edge a1=edge[d][f],a2=edge[z][x],s1=edge[b][f],s2=edge[z][y];
            g+=a1.g+a2.g-s1.g-s2.g;
            r+=a1.r+a2.r-s1.r-s2.r;
        }
        return {g,r};
    }
    inline bool endsFit(Move m) const {
        return hi[a[m.i]]>=m.i+(m.l-m.j) && lo[a[m.l]]<=m.l-(m.k-m.i);
    }
    bool legal(Move m) const {
        const int i=m.i,j=m.j,k=m.k,l=m.l;
        const bool gap=j+1<k;
        // With no gap it suffices to check arcs on the smaller side.
        bool left=gap || j-i<=l-k, right=gap || !left;
        for(int t=i;t<=j;t++) {
            int x=a[t];
            if(hi[x]<t+l-j) return false;
            if(left) for(int y:suc[x]) if(pos[y]>j && pos[y]<=l) return false;
        }
        for(int t=k;t<=l;t++) {
            int y=a[t];
            if(lo[y]>t+i-k) return false;
            if(right) for(int x:pre[y]) if(pos[x]>=i && pos[x]<k) return false;
        }
        int shift=(l-k)-(j-i);
        if(shift>0) {
            for(int t=j+1;t<k;t++) if(hi[a[t]]<t+shift) return false;
        } else if(shift<0) {
            for(int t=j+1;t<k;t++) if(lo[a[t]]>t+shift) return false;
        }
        return true;
    }
    void apply(Move m,ll dc,Edge e) {
        if(m.j+1==m.k) rotate(a.begin()+m.i,a.begin()+m.k,a.begin()+m.l+1);
        else if(m.j-m.i==m.l-m.k)
            swap_ranges(a.begin()+m.i,a.begin()+m.j+1,a.begin()+m.k);
        else {
            int tmp[K],s=0;
            for(int t=m.k;t<=m.l;t++) tmp[s++]=a[t];
            for(int t=m.j+1;t<m.k;t++) tmp[s++]=a[t];
            for(int t=m.i;t<=m.j;t++) tmp[s++]=a[t];
            copy(tmp,tmp+s,a.begin()+m.i);
        }
        rebuild(m.i,m.l);
        v.c+=dc; v.g+=e.g; v.r+=e.r;
    }
};

// Full scans of swaps and both directions of insertion. Best move per
// selected index. During repair the only objective is decreasing cost.
bool descent(Route& z,bool repair,int passes,double until) {
    bool any=false;
    for(int pass=0;pass<passes;pass++) {
        bool change=false;
        for(int p=1;p<=n;p++) {
            if((p&7)==1 && elapsed()>=until) return any;
            if(lo[z.a[p]]==hi[z.a[p]]) continue;
            Move take{};
            ll save=0;
            Edge se{};
            double best=objective(z.v.g,z.v.r,z.v.c);
            auto tryMove=[&](Move m) {
                if(!z.endsFit(m)) return;
                ll dc=z.deltaCost(m);
                if(repair) {
                    if(dc<save && z.legal(m)) take=m,save=dc;
                } else if(z.v.c+dc<=B) {
                    Edge e=z.deltaEdges(m);
                    double s=objective(z.v.g+e.g,z.v.r+e.r,z.v.c+dc);
                    if(s>best+1e-14 && z.legal(m)) take=m,save=dc,se=e,best=s;
                }
            };
            int x=z.a[p];
            for(int q=lo[x];q<=hi[x];q++) if(q!=p) {
                tryMove(relocate(p,q));
                if(q>p) tryMove(exchange(p,q));
            }
            if(take.i) {
                z.apply(take,save,repair ? z.deltaEdges(take) : se);
                change=any=true;
                if(repair && z.v.c<=B) { pool.offer(z.a); return true; }
            }
        }
        if(!change) break;
        pool.offer(z.a);
    }
    return any;
}

// Move an entire predecessor-closed subset of a segment to its front.
// Scan from the chosen pivot backwards. A job joins the front if needed
// by it, or if shifting it behind that group would miss its deadline.
// In reverse time swap O with P, so the same cost formula applies.
bool groupPass(Route& z,int rev,double until) {
    const int *r=releaseAt[rev],*h=due[rev];
    const int *o=rev?P:O,*w=rev?O:P;
    auto at=[&](int i){return rev?n+1-i:i;};
    bool improved=false;
    int required[K]={};
    for(int p=2;p<=n;p++) {
        if((p&15)==0 && elapsed()>=until) break;
        int pivot=z.a[at(p)];
        if(r[pivot]>=p) continue;
        required[pivot]=p;
        int slack=n,len=0,outSum=0,priceSum=0,best=0;
        ll delta=0,low=0;
        for(int i=p;i>=1;i--) {
            int x=z.a[at(i)];
            if(required[x]==p || h[x]<i+len) {
                required[x]=p;
                for(int y:(rev?suc[x]:pre[x])) required[y]=p;
                slack=min(slack,i-r[x]);
                outSum+=o[x]; priceSum+=w[x]; ++len;
            } else {
                if(slack==0) break;
                --slack;
                delta+=ll(outSum)*w[x]-ll(o[x])*priceSum;
                if(delta<low) { low=delta; best=i; }
            }
        }
        if(!best) continue;
        Order a=z.a;
        int t=best;
        for(int front=1;front>=0;--front) for(int i=best;i<=p;i++) {
            int x=z.a[at(i)];
            if((required[x]==p)==front) a[at(t++)]=x;
        }
        Value v;
        if(!check(a,v,false) || v.c!=z.v.c+low) continue;
        z.load(a); improved=true;
        if(v.c<=B) break;
    }
    if(improved) pool.offer(z.a);
    return improved;
}

// Re-optimize costs on k chosen slots, including the interactions with all
// frozen jobs. Each subset retains exactly one cheapest prefix. At k<=20
// this can also solve the complete budget problem when few jobs are mobile.
bool costDP(Route& z,vector<int> slots,double until) {
    int k=int(slots.size());
    if(k<2 || k>20 || elapsed()>=until) return false;
    sort(slots.begin(),slots.end());
    int id[20],bit[K]={},need[20]={},allowed[20]={};
    ll fixed[20][20];
    for(int j=0;j<k;j++) {
        id[j]=z.a[slots[j]]; bit[id[j]]=1<<j;
    }
    int op[20]={},pa[20]={};
    for(int i=1;i<=n;i++) if(!bit[z.a[i]]) {
        int x=z.a[i];
        for(int t=0;t<k;t++) {
            if(i<slots[t]) op[t]+=O[x];
            else pa[t]+=P[x];
        }
    }
    for(int j=0;j<k;j++) {
        int x=id[j],l=lo[x],h=hi[x];
        for(int y:pre[x]) {
            if(bit[y]) need[j]|=bit[y];
            else l=max(l,z.pos[y]+1);
        }
        for(int y:suc[x]) if(!bit[y]) h=min(h,z.pos[y]-1);
        for(int t=0;t<k;t++) {
            if(l<=slots[t] && slots[t]<=h) allowed[t]|=1<<j;
            fixed[t][j]=ll(op[t])*P[x]+ll(O[x])*pa[t];
        }
    }
    int all=(1<<k)-1;
    vector<ll> dp(all+1,INF);
    vector<int> out(all+1);
    vector<unsigned char> last(all+1);
    dp[0]=0;
    for(int mask=0;mask<all;mask++) {
        if((mask&1023)==0 && elapsed()>=until) return false;
        if(mask) out[mask]=out[mask&(mask-1)]+O[id[__builtin_ctz(unsigned(mask))]];
        if(dp[mask]==INF) continue;
        int t=__builtin_popcount(unsigned(mask));
        for(int v=allowed[t]&~mask;v;v&=v-1) {
            int j=__builtin_ctz(unsigned(v));
            if(need[j]&~mask) continue;
            int b=mask|(1<<j);
            ll c=dp[mask]+fixed[t][j]+ll(out[mask])*P[id[j]];
            if(c<dp[b]) { dp[b]=c; last[b]=(unsigned char)j; }
        }
    }
    if(dp[all]==INF) return false;
    Order a=z.a;
    for(int t=k-1;t>=0;t--) {
        int j=last[all]; a[slots[t]]=id[j]; all^=1<<j;
    }
    Value v;
    if(!check(a,v,false) || v.c>=z.v.c) return false;
    z.load(a); pool.offer(a);
    return true;
}

// DP by overlap of intervals. A bit is reused only AFTER its old window
// expires. At step t all expired jobs are done and no future job is done.
// The set of completed active jobs determines both the prefix output and
// every remaining constraint. With radius=n this minimizes cost globally;
// a smaller radius is an exact local repair around the current order.
bool windowDP(Route& z,int radius,double until,const Order* guide=nullptr) {
    constexpr int MAXW=20;
    if(elapsed()>=until) return false;
    int left[K],right[K],bit[K]={},expire[K]={},active[K]={},need[K]={};
    int who[K][MAXW]={};
    int width=0;
    for(int x=1;x<=n;x++) {
        left[x]=max(lo[x],z.pos[x]-radius);
        right[x]=min(hi[x],z.pos[x]+radius);
        if(guide) {
            // Search the corridor between two parents, plus one slot.
            // Min/max preserve the strict release order of both parents.
            left[x]=max(left[x],min((*guide)[x],z.pos[x])-1);
            right[x]=min(right[x],max((*guide)[x],z.pos[x])+1);
        }
    }
    for(int t=1;t<=n;t++) {
        active[t]=active[t-1]&~expire[t-1];
        for(int j=0;j<MAXW;j++) who[t][j]=who[t-1][j];
        for(int x=1;x<=n;x++) if(left[x]==t) {
            int j=0;
            while(j<MAXW && (active[t]&(1<<j))) ++j;
            if(j==MAXW) return false;
            width=max(width,j+1);
            bit[x]=1<<j;
            who[t][j]=x;
            active[t]|=bit[x];
            expire[right[x]]|=bit[x];
        }
    }
    int states=1<<width;
    if(ll(states)*(n+1)>48000000LL) return false;
    // Both original and radius-limited releases increase on each arc.
    // A predecessor can expire while its successor is still active, so
    // compute this mask anew at each position, before expanding the layer.
    vector<unsigned char> parent(size_t(states)*(n+1));
    vector<ll> dp(states,INF),next(states,INF);
    vector<int> tokens(states),newTokens(states),cur(1,0),out;
    dp[0]=0; tokens[0]=L0;
    for(int t=1;t<=n;t++) {
        for(int b=active[t];b;b&=b-1) {
            int x=who[t][__builtin_ctz(unsigned(b))];
            need[x]=0;
            for(int y:pre[x]) if(right[y]>=t) need[x]|=bit[y];
        }
        out.clear();
        int it=0;
        for(int mask:cur) {
            if((it++&511)==0 && elapsed()>=until) return false;
            ll base=dp[mask]; dp[mask]=INF;
            int must=expire[t]&~mask;
            if(must&(must-1)) continue;
            for(int b=must ? must : (active[t]&~mask);b;b&=b-1) {
                int j=__builtin_ctz(unsigned(b)),x=who[t][j];
                if(need[x]&~mask) continue;
                int m=(mask|(1<<j))&~expire[t];
                ll c=base+ll(tokens[mask])*P[x]+ll(W[x])*O[x];
                if(c<next[m]) {
                    if(next[m]==INF) out.push_back(m);
                    next[m]=c; newTokens[m]=tokens[mask]+O[x];
                    parent[size_t(t)*states+m]=(unsigned char)j;
                }
            }
        }
        dp.swap(next); tokens.swap(newTokens); cur.swap(out);
    }
    if(dp[0]>=z.v.c) return false;
    Order a{};
    int mask=0;
    for(int t=n;t>=1;t--) {
        int j=parent[size_t(t)*states+mask];
        a[t]=who[t][j];
        mask=(mask|expire[t])&~(1<<j);
    }
    Value v;
    if(!check(a,v,false) || v.c!=dp[0]) return false;
    z.load(a); pool.offer(a);
    return true;
}

// Time-bounded search for a budget witness. For a given set of placed
// jobs all continuations have the same remaining constraints. A prefix
// with greater cost cannot beat a cheaper prefix with the same set.
struct BudgetSearch {
    using Mask=array<uint32_t,16>;
    struct Memo { Mask set{}; ll loss=INF; };
    vector<Memo> table;
    Mask done{};
    Order path{};
    int d[K],hist[K]={};
    ll lost[K];
    pair<ll,int> cand[K][K];
    uint32_t hashOf[K];
    double until;
    bool stop=false;
    int nodes=0;
    void dfs(int t,ll bound,uint32_t hash) {
        if(t>n) { pool.offer(path); stop=pool.have; return; }
        if((nodes++&31)==0 && elapsed()>=until) { stop=true; return; }
        Memo& e=table[hash&(table.size()-1)];
        if(e.loss<=bound && e.set==done) return;
        e.set=done; e.loss=bound;
        int lim=cutoff(t,hist),sz=0;
        auto* c=cand[t];
        for(int x=1;x<=n;x++) if(!d[x] && lo[x]<=t && hi[x]>=t &&
                                      hi[x]<=lim && bound+lost[x]<=B)
            c[sz++]={lost[x]*(n+1)+rankOf[x],x};
        sort(c,c+sz);
        for(int j=0;j<sz && !stop;j++) {
            int x=c[j].second;
            path[t]=x; d[x]=-1; --hist[hi[x]];
            for(int y:suc[x]) --d[y];
            for(int y=1;y<=n;y++) lost[y]-=pen[y][x];
            done[x>>5]^=uint32_t(1)<<(x&31);
            dfs(t+1,bound+lost[x],hash^hashOf[x]);
            done[x>>5]^=uint32_t(1)<<(x&31);
            for(int y=1;y<=n;y++) lost[y]+=pen[y][x];
            for(int y:suc[x]) ++d[y];
            ++hist[hi[x]]; d[x]=0;
        }
    }
    void run(double limit) {
        until=limit;
        table.resize(1<<17);
        for(int x=1;x<=n;x++) {
            d[x]=degree[0][x]; ++hist[hi[x]];
            lost[x]=firstLoss[0][x]; hashOf[x]=random32();
        }
        dfs(1,lowerBound,0);
        vector<Memo>().swap(table);
    }
} budgetSearch;

// Edge proposals use a first-order ranking only. Acceptance and the
// incumbent always use the exact log score and exact integral budget.
constexpr int LIST=32;
int nearId[2][K][LIST],lengthOf[2][K];
vector<int> mobile;
// Mean value drop from the second to the ninth best usable arc of a node.
double spread=0;
// The standard deviation of all arcs misjudges temperatures when gains are
// sparse, clustered or bimodal. The drop among the best arcs is about 8/sqrt(n)
// deviations for uniform data. Correct only a clear misfit (log ratio > 0.55).
double calibration(double scale) {
    if(spread<=0) return 1;
    double f=log(sqrt(double(n))*spread/(8.05*scale));
    f=f>0.55?f-0.55:f<-0.55?f+0.55:0;
    return max(0.3,min(4.0,exp(0.45*f)));
}
constexpr double NORM=0.58;
static double price[2][K];
// Prices of the jobs as a source and as a target, so that every job has the same total
// weight on both sides (Sinkhorn). They remove popular targets from everybody's list.
void prices(double scale,double heat) {
    static float m[K][K]; double u[K],w[K];
    for(int x=1;x<=n;x++) {
        double top=-1e18;
        for(int y=1;y<=n;y++) top=max(top,double(edge[x][y].g)-scale*edge[x][y].r);
        for(int y=1;y<=n;y++) m[x][y]=x==y || reach[y][x] || lo[x]>=hi[y] || hi[x]+1<lo[y] ? 0.f : float(exp((edge[x][y].g-scale*edge[x][y].r-top)/heat));
        u[x]=top; w[x]=1;
    }
    double f[K];
    for(int it=0;it<12;it++) {
        double z[K]={};
        for(int x=1;x<=n;x++) {
            double t=1e-30; for(int y=1;y<=n;y++) t+=m[x][y]*w[y];
            f[x]=1/t; for(int y=1;y<=n;y++) z[y]+=m[x][y]*f[x];
        }
        for(int y=1;y<=n;y++) w[y]=1/max(z[y],1e-30);
    }
    for(int x=1;x<=n;x++) price[0][x]=u[x]-heat*log(f[x]),price[1][x]=-heat*log(w[x]);
}
// Mean distance between the best and the ninth best arc value of a job.
double heatOf(double scale) {
    double sum=0; int c=0;
    for(int x=1;x<=n;x++) {
        double v[K]; int k=0;
        for(int y=1;y<=n;y++) if(y!=x && !reach[y][x] && lo[x]<hi[y] && hi[x]+1>=lo[y]) v[k++]=-(edge[x][y].g-scale*edge[x][y].r);
        if(k>8) { nth_element(v,v+8,v+k); sum+=v[8]-*min_element(v,v+8); ++c; }
    }
    return max(1.0,c?sum/c:0);
}
double lists(const Route& z) {
    double gap=0; int gaps=0;
    double scale=0.000002*max(Q+z.v.g,1000);
    if(NORM>0) prices(scale,heatOf(scale)*NORM);
    double mean=0,sq=0,count=0;
    for(int x=1;x<=n;x++) {
        for(int rev=0;rev<2;rev++) {
            pair<double,int> buf[K];
            int len=0;
            for(int y=1;y<=n;y++) if(y!=x) {
                int i=rev?y:x,j=rev?x:y;
                if(reach[j][i] || lo[i]>=hi[j] || hi[i]+1<lo[j]) continue;
                if(reach[i][j]) {
                    bool via=false;
                    for(int w:pre[j]) if(reach[i][w]) { via=true; break; }
                    if(via) continue;
                }
                Edge e=edge[i][j];
                double val=e.g-scale*e.r;
                buf[len++]={price[!rev][y]-val,y};
                if(!rev) { mean+=val; sq+=val*val; ++count; }
            }
            int k=lengthOf[rev][x]=min(LIST,len);
            partial_sort(buf,buf+k,buf+len);
            for(int j=0;j<k;j++) nearId[rev][x][j]=buf[j].second;
            if(k>8) gap+=buf[8].first-buf[1].first,++gaps;
        }
    }
    spread=gaps ? gap/gaps/max(Q+z.v.g,1000) : 0;
    if(count<1) return 0;
    mean/=count;
    return sqrt(max(0.0,sq/count-mean*mean))/max(Q+z.v.g,1000);
}
inline int neighbor(int rev,int x) {
    int k=lengthOf[rev][x];
    if(!k) return 0;
    int j=rnd(k);
    return nearId[rev][x][rnd(j+1)];
}
inline int clampInt(int x,int l,int h) { return max(l,min(h,x)); }

// Propose a good directed edge a->b. A second candidate edge can specify
// the third cut of a rotation. The largest blocks often keep good runs intact.
bool guided(const Route& z,int x,Move& m) {
    int rev=rnd(2),y=neighbor(rev,x);
    if(!y) return false;
    int i=z.pos[rev?y:x],j=z.pos[rev?x:y];
    if(i+1==j) return false;
    int type=rnd(10);
    if(type<2) {
        int p=type ? i : j,q=type ? j-1 : i+1;
        if(q<1 || q>n) return false;
        m=exchange(min(p,q),max(p,q));
    } else if(type<5) {
        m=(random32()&1) ? relocate(i,j-(i<j)) : relocate(j,i+(i<j));
        if(m.i<1 || m.l>n) return false;
    } else if(i<j) {
        if(random32()&1) {
            int l=z.pos[neighbor(1,z.a[i+1])];
            if(l<j || type==5) l=j+rnd(min(n+1-j,5));
            m={i+1,j-1,j,l};
        } else {
            int s=z.pos[neighbor(0,z.a[j-1])];
            if(!s || s>i || type==5) s=i-rnd(min(i,5));
            m={s,i,i+1,j-1};
        }
    } else {
        int t=(random32()&1) ? z.pos[neighbor(1,z.a[i+1])]
                             : z.pos[neighbor(0,z.a[j-1])]-1;
        if(t<j || t>=i) t=j+rnd(i-j);
        m={j,t,t+1,i};
    }
    return true;
}
inline bool propose(const Route& z,bool repair,Move& m) {
    int x=mobile[rnd(int(mobile.size()))],p=z.pos[x];
    int type=rnd(100);
    if(!repair && type>=55) return guided(z,x,m);
    int width=hi[x]-lo[x]+1;
    int q=lo[x]+rnd(width);
    if(type<9) q=p+((random32()&1)?1:-1);
    else if(type<30 || (repair && type>=70))
        q=clampInt(p+rnd(25)-12,lo[x],hi[x]);
    if(p==q || q<1 || q>n) return false;
    int i=min(p,q),l=max(p,q);
    if(type<9 || type%5<=1) m=relocate(p,q);
    else if(type%5==2) m=exchange(i,l);
    else if(type%5==3) {
        int j;
        if(random32()&1) j=i+rnd(l-i);
        else j=(p==i ? i+rnd(min(5,l-i)) : l-1-rnd(min(5,l-i)));
        m={i,j,j+1,l};
    } else {
        int h=min((l-i+1)/2,5),a=1+rnd(h);
        int b=(random32()&1) ? a : 1+rnd(h);
        m={i,i+a-1,l-b+1,l};
    }
    return true;
}

// If two prefixes contain the same jobs, the next segment starts with the
// same token count. Between consecutive such cuts, take the cheaper parent.
// All cross-segment arcs remain oriented, and no job changes its window.
void recombine(const Route& z) {
    const Order& a=pool.cheap;
    Order mix=a;
    ll da=0,dz=0;
    int last=0,far=0,oa=0;
    bool better=false;
    for(int t=1;t<=n;t++) {
        int x=a[t],y=z.a[t];
        far=max(far,z.pos[x]);
        da+=ll(oa)*P[x]; oa+=O[x];
        dz+=ll(z.po[t-1])*P[y];
        if(far==t) {
            if(dz<da) {
                copy(z.a.begin()+last+1,z.a.begin()+t+1,mix.begin()+last+1);
                better=true;
            }
            last=t; da=dz=0;
        }
    }
    if(better) pool.offer(mix);
}

// Temperature is in log-score units (or normalized cost units in repair).
// Read the clock in small batches, including when proposals are rejected.
void anneal(Route& z,bool repair,double temp,double finish,double until,bool seekFirst=true) {
    double start=elapsed();
    if(start>=until || mobile.size()<2) return;
    double rate=log(finish/temp)/(until-start);
    int batch=0;
    double old=objective(z.v.g,z.v.r,z.v.c);
    while(true) {
        if(repair && (++batch&3)==0) {
            recombine(z);
            if(seekFirst && pool.have) return;
        }
        double now=elapsed();
        if(now>=until) break;
        double T=temp*exp(rate*(now-start));
        for(int step=0;step<512;step++) {
            Move m;
            if(!propose(z,repair,m) || !z.endsFit(m)) continue;
            ll dc=z.deltaCost(m),cost=z.v.c+dc;
            if(!repair && cost>B) continue;
            Edge delta{};
            double change,s=old;
            if(repair) change=-double(dc)*invB;
            else {
                delta=z.deltaEdges(m);
                s=objective(z.v.g+delta.g,z.v.r+delta.r,cost);
                change=s-old;
                if(s<-1e90 && old<-1e90) change=-double(dc)*invB-0.000002*delta.r;
            }
            if(change<0 && (change < -23*T || unit()>exp(change/T))) continue;
            if(!z.legal(m)) continue;
            if(repair) delta=z.deltaEdges(m);
            z.apply(m,dc,delta);
            old=s;
            if(repair) {
                if(cost<pool.minCost) pool.offer(z.a);
                if(seekFirst && pool.have) return;
            } else if(s>pool.score+1e-14) pool.offer(z.a);
        }
    }
}

vector<int> slotsOf(const Route& z) {
    vector<int> s;
    for(int i=1;i<=n;i++) if(lo[z.a[i]]<hi[z.a[i]]) s.push_back(i);
    return s;
}
void recover() {
    Route z;
    z.load(pool.cheap);
    if(freeJobs<=20) {
        costDP(z,slotsOf(z),END_TIME);
        if(pool.have) return;
    }
    if(freeJobs>20) {
        windowDP(z,n,min(END_TIME,elapsed()+0.42));
        if(pool.have) return;
    }
    double until=min(END_TIME,elapsed()+0.14);
    descent(z,true,8,until);
    pool.offer(z.a);
    if(pool.have) return;
    for(int i=0;i<6 && !pool.have;i++) {
        bool moved=groupPass(z,0,until);
        if(pool.have) return;
        if(!groupPass(z,1,until) && !moved) break;
    }
    if(pool.have) return;
    windowDP(z,5,min(END_TIME,elapsed()+0.09));
    if(pool.have) return;
    if(elapsed()<END_TIME-0.02)
        budgetSearch.run(min(END_TIME-0.01,elapsed()+(n<=80?0.48:0.12)));
    if(pool.have) return;
    for(int iter=0;elapsed()<END_TIME;iter++) {
        if(iter%3==1) {
            Order a;
            if(!construct(a,(iter/3)&1,3,END_TIME)) break;
            pool.offer(a);
            if(pool.have) return;
            z.load(a);
        } else z.load(pool.cheap);
        double hot=(iter==0 ? 0.030 : 0.0005+0.07*unit()*unit())/max(10,n);
        if(iter%3==2) hot=(0.0006+0.007*unit())/n;
        double slice=min(END_TIME,elapsed()+(iter%5==0 ? 0.235 : 0.065));
        anneal(z,true,hot,min(hot*0.10,0.00015/n),slice);
        if(pool.have) return;
        if(iter%3==1) {
            groupPass(z,1,END_TIME);
            if(pool.have) return;
            groupPass(z,0,END_TIME);
            if(pool.have) return;
        }
        Order guide=z.pos;
        z.load(pool.cheap);
        if(!windowDP(z,n,min(END_TIME,elapsed()+0.030),&guide))
            windowDP(z,7,min(END_TIME,elapsed()+0.012),&guide);
        if(pool.have) return;
        groupPass(z,iter&1,END_TIME);
        if(pool.have) return;
        groupPass(z,1-(iter&1),END_TIME);
        if(pool.have) return;
        descent(z,true,4,min(END_TIME,elapsed()+0.055));
        pool.offer(z.a);
        if(pool.have) return;
        if(iter%3==0) {
            windowDP(z,7,min(END_TIME,elapsed()+0.15));
            if(pool.have) return;
        }
        vector<int> s=slotsOf(z);
        for(int j=0;j<5 && elapsed()<END_TIME;j++) {
            vector<int> pick=s;
            if(pick.size()>14) {
                if(j%2==0) {
                    int start=rnd(int(s.size())-13);
                    pick.assign(s.begin()+start,s.begin()+start+14);
                } else {
                    for(int t=0;t<14;t++) swap(pick[t],pick[t+rnd(int(s.size())-t)]);
                    pick.resize(14);
                }
            }
            costDP(z,pick,END_TIME);
            if(pool.have) return;
        }
    }
}

// Construct rotations close to a useful pair or along the current order.
// In directed paths, internal edges of an intact piece have zero delta.
// Guided moves win 2-3x more per proposal, so improve() favors them; binding()
// keeps a mix of 24% because near-binding budgets need wider window moves.
int guidedShare=95;
inline bool fastProposal(const Route& z,Move& m) {
    int x=mobile[rnd(int(mobile.size()))],p=z.pos[x];
    int type=rnd(100);
    if(type<guidedShare) return guided(z,x,m);
    if(guidedShare!=24) type=24+rnd(76);
    if(type<37) {
        int i=p,j=lo[x]+rnd(hi[x]-lo[x]+1);
        if(j==i) return false;
        if(type<=28) m=relocate(i,j);
        else m=exchange(min(i,j),max(i,j));
        return true;
    }
    int w=type<68 ? 8 : type<86 ? 22 : 59;
    int q=clampInt(p+rnd(w+w)-w+int(random32()&1),1,n);
    if(q==p) return false;
    int i=min(p,q),l=max(p,q),d=l-i;
    int op=rnd(10);
    if(op<2) m=relocate(p,q);
    else if(op<4) m=exchange(i,l);
    else if(op<8) {
        int j=i+rnd(d);
        m={i,j,j+1,l};
    } else {
        int a=1+rnd(min((d+1)/2,6)),b=op==8 ? a : 1+rnd(d+1-a);
        m={i,i+a-1,l-b+1,l};
    }
    return true;
}
double noiseTable[16384];
// At the beginning of a cooling phase, combine inbound and outbound
// candidate lists. Multiplicity controls sampling only, never the score.
// Store node IDs, so that every draw uses the current positions.
struct Link { uint16_t x,y; };
static vector<uint16_t> arcs; // entries are (r*K+x)*LIST+j
// The same entries in random order as columns, so that a run of neighbours is a random sample.
// The first 1024 are repeated behind the end. place: matrix entry and row of every draw.
static vector<int16_t> drawV; static vector<uint16_t> drawX,drawY; static vector<pair<int,int>> place;
// ---------------------------------------------------------------------------
// Fast annealing core. Arc values (gain minus risk at the current Q+G) are kept
// as 16-bit integers in two matrices (by source and by target), and the route
// in two mirrored views, so one SIMD kernel scores eight third cuts at once.
// The kernel only filters: survivors are re-evaluated exactly in integers.
constexpr int PAD=16, SL=1024;   // SL: offset of the stored window tightness
alignas(16) static int16_t mat[2][K+2][512]; // [0][x][y]=value of x->y, [1] is its transpose
#define arcOut mat[0]
#define arcIn mat[1]
alignas(16) static uint32_t packed[K+2][512]; // exact arc: risk<<20 | gain
alignas(16) static int16_t gainQ[K+2][512],riskQ[K+2][512]; // gain/4 and risk*32
alignas(16) static float noiseF[4096+16];
alignas(16) static const int16_t laneMask[17]={-1,-1,-1,-1,-1,-1,-1,-1,0,0,0,0,0,0,0,0,0};
#define KNOB(name,def) constexpr double name=def;
#define TUNE(name,def) static double name=def;
#define PUT(name,v) name=v;
KNOB(FPASS,0.35)  // share of drawn arcs that reach the window test
KNOB(KAP,1.0)    // softness of that filter, in temperatures
KNOB(NSING,1)    // window proposals per batch of draws
TUNE(GSH,0.1)    // share of the passing arcs used for a general move
KNOB(BATCHK,64)  // draws per batch
KNOB(TMUL,1.4)
KNOB(QTOL,600)
KNOB(RELAB,0.12) // seconds between renumberings of the jobs along the route
TUNE(LW,60) TUNE(LT,6) // local price: half window in positions, best arcs averaged
struct View {
    // th/tl: SL minus the slack of the job at t towards larger/smaller positions.
    int16_t s[K+2*PAD],th[K+2*PAD],tl[K+2*PAD],del[K+2*PAD];
    int32_t o[K+2*PAD],p[K+2*PAD];
};
struct Core {
    alignas(16) View vw[2];
    // Jobs are renumbered by their route position when a run starts and then every RELAB
    // seconds, so the matrix entries of consecutive route jobs share cache lines.
    // ext: original number; the arrays below use the new numbers.
    int ext[K],in[K],jo[K],jp[K],jl[K],jh[K],count[2][K];
    uint16_t near[2][K][LIST],mob[K]; int mobs=0;
    int16_t pos[K];
    int16_t cur[2*K]; // value of the route arc out of job x: [x], into it: [K+x]
    // tight[d][t][v]: last position up to t of view d whose job has at most v positions of slack to the right.
    alignas(16) int16_t tight[2][K+2*PAD][8];
    Value v; ll nApplied=0,nDrawn=0;
    // CSR adjacency
    uint16_t adj[2][5008],four[2][K][4]; int first[2][K]; // four: the first ones, padded with job 0
    // quantization
    bool soft=false; double OVER=0.3,OGAIN=0.02,floorB=0; // priced budget
    double rho=-1,quantum=1,refZ=0; // value unit in thousandths of gain
    // random numbers
    uint32_t rb[1024+4]; int at=1024; __m128i rs;
    uint8_t slotTab[256];
    alignas(16) uint8_t squeeze[256][8]; // positions of the set bits
    int lbC=0,rbC=0,limV[2]; // cut limits; limV: the right one of each view
    float limR[2];

    inline void refill() {
        __m128i x=rs;
        for(int i=0;i<1024;i+=4) {
            x=_mm_xor_si128(x,_mm_slli_epi32(x,13));
            x=_mm_xor_si128(x,_mm_srli_epi32(x,17));
            x=_mm_xor_si128(x,_mm_slli_epi32(x,5));
            _mm_storeu_si128((__m128i*)(rb+i),x);
        }
        rs=x; at=0;
    }
    inline uint32_t r32() { if(at==1024) refill(); return rb[at++]; }
    static inline int scale(uint32_t r,int m) { return int((uint64_t(r)*uint32_t(m))>>32); }
    inline int rn(int m) { return scale(r32(),m); }

    void init() {
        // xorshift lanes must not be shifts of each other: hash the seeds.
        uint32_t q[4]; for(int j=0;j<4;j++) { uint32_t h=(random32()+j)*2654435761u; h=(h^(h>>15))*2246822519u; h=(h^(h>>13))*3266489917u; q[j]=(h^(h>>16))|1u; }
        rs=_mm_loadu_si128((const __m128i*)q);
        for(int j=0;j<4096;j++) noiseF[j]=float(-log((j+0.5)/4096.0));
        for(int j=4095;j>0;j--) swap(noiseF[j],noiseF[rnd(j+1)]);
        for(int j=0;j<16;j++) noiseF[4096+j]=noiseF[j];
        for(int m=0;m<256;m++) for(int j=0,k=0;j<8;j++) if(m>>j&1) squeeze[m][k++]=uint8_t(j);
        // P(slot=j) of neighbor() with 32 candidates: sum over k>=j of 1/(32(k+1))
        double cum=0; int f=0;
        for(int j=0;j<32;j++) {
            for(int k=j;k<32;k++) cum+=1.0/(32*(k+1));
            int to=j==31?256:int(cum*256+0.5);
            while(f<to) slotTab[f++]=uint8_t(j);
        }
    }
    // Number the jobs along the route z.
    void relabel(const Route& z) {
        ext[0]=0;
        for(int t=1;t<=n;t++) { ext[t]=z.a[t]; in[ext[t]]=t; }
        int c[2]={0,0}; mobs=0;
        for(int t=1;t<=n;t++) {
            const int x=ext[t]; const Edge* e=edge[x];
            for(int u=1;u<=n;u++) { const Edge q=e[ext[u]]; packed[t][u]=uint32_t(q.r)<<20|uint32_t(q.g); }
            for(int u=0;u<=n;u+=8) {
                const __m128i a=_mm_load_si128((const __m128i*)&packed[t][u]),b=_mm_load_si128((const __m128i*)&packed[t][u+4]),low=_mm_set1_epi32((1<<20)-1);
                _mm_store_si128((__m128i*)&gainQ[t][u],_mm_packs_epi32(_mm_srli_epi32(_mm_and_si128(a,low),2),_mm_srli_epi32(_mm_and_si128(b,low),2)));
                _mm_store_si128((__m128i*)&riskQ[t][u],_mm_slli_epi16(_mm_packs_epi32(_mm_srli_epi32(a,20),_mm_srli_epi32(b,20)),5));
            }
            jo[t]=O[x]; jp[t]=P[x]; jl[t]=lo[x]; jh[t]=hi[x];
            if(lo[x]<hi[x]) mob[mobs++]=uint16_t(t);
            first[0][t]=c[0]; first[1][t]=c[1];
            for(int y:suc[x]) adj[0][c[0]++]=uint16_t(in[y]);
            for(int y:pre[x]) adj[1][c[1]++]=uint16_t(in[y]);
            for(int r=0;r<2;r++) {
                uint16_t *a=adj[r]+first[r][t],*b=adj[r]+c[r];
                if(r) sort(a,b,greater<uint16_t>()); else sort(a,b);
                for(int j=0;j<4;j++) four[r][t][j]=a+j<b?a[j]:uint16_t(0);
                count[r][t]=lengthOf[r][x];
                for(int j=0;j<lengthOf[r][x];j++) near[r][t][j]=uint16_t(in[nearId[r][x][j]]);
            }
        }
        first[0][n+1]=c[0]; first[1][n+1]=c[1];
    }
    // Refresh both matrices for the current Q+G.
    // Defects: while the anneal cools, an arc worth less than flo (thousandths of gain) counts
    // as flo. A move may then close with one arbitrary arc at a bounded loss, and such arcs
    // wander and vanish in pairs with later moves. The floor of arc x->y follows the prices
    // f0[x]+f1[y]: what the best arcs of a job to jobs near its present position are worth,
    // so a defect is cheap where a good arc is at hand to close it. floorR
    // usable arcs per job lie above it, floorK scales its distance to the mean route arc.
    bool defects=false; double flo=-1e18,floorK=1,floorR=0;
    static inline double worth(uint32_t e,double rho) { return double(e&0xfffff)-rho*double(e>>20); }
    alignas(16) float f0[K+10]={},f1[K+10]={};
    inline double bonus(int a,int b) const { return a&&b ? max(0.0,flo+f0[a]+f1[b]-worth(packed[a][b],rho)) : 0; }
    int countDefects() const { int c=0; const int16_t* s=vw[0].s+PAD; for(int t=1;t<n;t++) c+=bonus(s[t],s[t+1])>0; return c; }
    void setFloor() {
        const int16_t* s=vw[0].s+PAD; static int bin[4096]; memset(bin,0,sizeof bin);
        refZ=max(1,Q+v.g); rho=0.000002*refZ;
        double a0=0,a1=0; for(int x=1;x<=n;x++) a0+=price[0][x]/n,a1+=price[1][x]/n;
        for(int x=1;x<=n;x++) f0[x]=float(price[0][ext[x]]-a0),f1[x]=float(price[1][ext[x]]-a1);
        {
            // Local price of a job: what its best arcs to jobs near its present position are worth.
            const int W=int(LW),T=int(LT); static float g[2][K]; double mean[2]={0,0};
            for(int d=0;d<2;d++) for(int t=1;t<=n;t++) {
                const int x=s[t]; float top[16]; int c=0;
                for(int u=max(1,t-W);u<=min(n,t+W);u++) if(u!=t) {
                    const int y=s[u],a=d?y:x,b=d?x:y; if(jl[a]>=jh[b] || jh[a]+1<jl[b]) continue;
                    float q=float(worth(packed[a][b],rho))-(d?f0[y]:f1[y]);
                    if(c<T) top[c++]=q; else if(q>top[T-1]) top[T-1]=q; else continue;
                    for(int k=c-1;k>0 && top[k]>top[k-1];k--) swap(top[k],top[k-1]);
                }
                float a=0; for(int k=0;k<c;k++) a+=top[k]/float(c);
                g[d][x]=c?a:-1e9f; if(c) mean[d]+=a/n;
            }
            for(int d=0;d<2;d++) for(int x=1;x<=n;x++) { float& f=(d?f1:f0)[x]; if(g[d][x]>-1e8f) f=float(g[d][x]-mean[d]); }
        }
        double m=0; for(int t=1;t<n;t++) m+=(worth(packed[s[t]][s[t+1]],rho)-f0[s[t]]-f1[s[t+1]])/max(1,n-1);
        const double low=-1000*rho,w=4095.0/(100001-low); int all=0,c=0,b=4095; 
        for(int x=1;x<=n;x++) for(int y=1;y<=n;y++) if(x!=y && jl[x]<jh[y] && jh[x]+1>=jl[y]) {
            const double q=worth(packed[x][y],rho)-f0[x]-f1[y]; ++all; ++bin[max(0,min(4095,int((q-low)*w)))];
        }
        for(;b>0 && c<min(floorR*n,0.9*all);b--) c+=bin[b];
        flo=m-max(1.0,m-(low+(b+1)/w))*floorK;
        if(flo<low) defects=false;
    }
    void quantize() {
        refZ=max(1,Q+v.g);
        rho=0.000002*refZ;
        quantum=max(100000.0,rho*1000)/10900;
        // Value = gain/quantum - risk*rho/quantum in 16-bit fixed point, floored; both matrices in one pass.
        const __m128i kg=_mm_set1_epi16(short(4*32768/quantum+0.5)),kr=_mm_set1_epi16(short(rho/quantum*1024+0.5)),zero=_mm_setzero_si128();
        auto fit=[&](double x) { return short(max(-32768.0,min(32767.0,x/quantum))); };
        alignas(16) int16_t fy[512]={}; if(defects) for(int y=1;y<=n;y++) fy[y]=fit(f1[y]);
        for(int x=0;x<=n;x+=8) {
            __m128i fx[8]; for(int j=0;j<8;j++) fx[j]=_mm_set1_epi16(defects?fit(flo+f0[x+j]):short(-32768));
            for(int y=0;y<=n;y+=8) {
                __m128i a[8],b[8]; const __m128i f=_mm_load_si128((const __m128i*)(fy+y));
                for(int j=0;j<8;j++) a[j]=_mm_max_epi16(_mm_adds_epi16(fx[j],f),_mm_sub_epi16(_mm_mulhrs_epi16(_mm_load_si128((const __m128i*)&gainQ[x+j][y]),kg),_mm_mulhrs_epi16(_mm_load_si128((const __m128i*)&riskQ[x+j][y]),kr)));
                if(!x) a[0]=zero;
                if(!y) for(int j=0;j<8;j++) a[j]=_mm_insert_epi16(a[j],0,0);
                for(int j=0;j<8;j++) _mm_store_si128((__m128i*)&arcOut[x+j][y],a[j]);
                for(int j=0;j<4;j++) b[2*j]=_mm_unpacklo_epi16(a[j],a[j+4]),b[2*j+1]=_mm_unpackhi_epi16(a[j],a[j+4]);
                for(int j=0;j<4;j++) a[2*j]=_mm_unpacklo_epi16(b[j],b[j+4]),a[2*j+1]=_mm_unpackhi_epi16(b[j],b[j+4]);
                for(int j=0;j<4;j++) b[2*j]=_mm_unpacklo_epi16(a[j],a[j+4]),b[2*j+1]=_mm_unpackhi_epi16(a[j],a[j+4]);
                for(int j=0;j<8;j++) _mm_store_si128((__m128i*)&arcIn[y+j][x],b[j]);
            }
        }
        const int m=int(arcs.size());
        const int16_t* from=&mat[0][0][0]; int16_t* to=drawV.data(); for(const auto& [f,t]:place) to[t]=from[f];
        for(int i=0;i<1024 && m;i++) drawV[m+i]=drawV[i];
        for(int t=0;t<=n;t++) setDel(t);
    }
    // Positions i..l changed in the forward view: refresh everything derived but del.
    void rebuild(int i,int l) {
        int16_t *s=vw[0].s+PAD,*h=vw[0].th+PAD,*w=vw[0].tl+PAD; int32_t *o=vw[0].o+PAD,*p=vw[0].p+PAD;
        int16_t *s1=vw[1].s+PAD+n+1,*h1=vw[1].th+PAD+n+1,*w1=vw[1].tl+PAD+n+1; int32_t *o1=vw[1].o+PAD+n,*p1=vw[1].p+PAD+n;
        const int tp=p[n],to=o[n];
        int co=o[i-1],cp=p[i-1];
        for(int t=i;t<=l;t++) {
            int x=s[t]; pos[x]=int16_t(t);
            co+=jo[x]; cp+=jp[x]; o[t]=co; p[t]=cp;
            int16_t a=int16_t(SL-jh[x]+t),b=int16_t(SL+jl[x]-t);
            h[t]=a; w[t]=b;
            s1[-t]=int16_t(x); h1[-t]=b; w1[-t]=a;
            o1[-t]=tp-cp; p1[-t]=to-co; // mirrored prefix at n-t covers jobs after t
        }
        tables(i,l);
    }
    void tables(int i,int l) {
        const __m128i lim=_mm_setr_epi16(SL-1,SL-2,SL-3,SL-4,SL-5,SL-6,SL-7,SL-8),one=_mm_set1_epi16(1);
        for(int d=0;d<2;d++) {
            const int16_t* h=vw[d].th+PAD; __m128i* T=(__m128i*)tight[d]+PAD;
            const int f=d?n+1-l:i,e=d?n+1-i:l;
            __m128i c=T[f-1],at=_mm_set1_epi16(short(f));
            for(int t=f;t<=n;t++) {
                c=_mm_max_epi16(c,_mm_and_si128(_mm_cmpgt_epi16(_mm_set1_epi16(h[t]),lim),at));
                if(t>e && _mm_movemask_epi8(_mm_cmpeq_epi16(c,T[t]))==0xffff) break;
                T[t]=c; at=_mm_add_epi16(at,one);
            }
        }
    }
    void load(const Route& z,int lb,int rb) {
        memset(vw,0,sizeof vw); memset(tight,0,sizeof tight);
        int16_t* s=vw[0].s+PAD;
        relabel(z);
        for(int t=1;t<=n;t++) s[t]=int16_t(t);
        vw[0].o[PAD+n]=z.po[n]; vw[0].p[PAD+n]=z.pp[n];
        vw[1].o[PAD+n]=z.pp[n]; vw[1].p[PAD+n]=z.po[n];
        pos[0]=0;
        rebuild(1,n); v=z.v;
        lbC=lb; rbC=rb; limV[0]=rb; limV[1]=n-lb;
        if(defects) setFloor();
        drawTable();
        quantize();
    }
    // Multiplicity of a candidate arc in the draws: list rank times closeness.
    void drawTable() {
static const int weight[LIST]={16,12,10,9,8,7,7,6,6,5,5,5,4,4,4,3,3,3,3,2,2,2,2,2,1,1,1,1,1,1,1,1};
        arcs.clear();
        for(int i=0;i<mobs;i++) for(int r=0,x=mob[i];r<2;r++) for(int j=0;j<count[r][x];j++) {
            const int y=near[r][x][j],a=pos[r?y:x],b=pos[r?x:y]-1;
            if(min(a,b)<lbC || max(a,b)>rbC) continue;
            for(int k=(1+(weight[j]*32)/(32+abs(a-b))+int(random32()&1))>>1;k>0;k--) arcs.push_back(uint16_t((r*K+x)*LIST+j));
        }
        const int m=int(arcs.size()); place.resize(m); if(!m) return;
        place.resize(m); drawV.resize(m+1024); drawX.resize(m+1024); drawY.resize(m+1024);
        for(int i=0;i<m;i++) place[i].second=i;
        for(int i=m-1;i>0;i--) swap(place[i].second,place[rn(i+1)].second);
        for(int i=0;i<m;i++) {
            const int c=arcs[i]>>5,j=arcs[i]&31,r=c>=K,x=c-r*K,y=near[r][x][j];
            const int to=place[i].second; drawX[to]=uint16_t(r?y:x); drawY[to]=uint16_t(K+(r?x:y));
            place[i].first=int(&mat[r][x][y]-&mat[0][0][0]);
        }
        for(int i=0;i<1024;i++) drawX[m+i]=drawX[i],drawY[m+i]=drawY[i];
    }
    void store(Route& z) const {
        for(int t=1;t<=n;t++) z.a[t]=ext[vw[0].s[PAD+t]];
        z.v=v; z.rebuild(1,n);
    }
    void offer() const {
        Order a{};
        for(int t=1;t<=n;t++) a[t]=ext[vw[0].s[PAD+t]];
        pool.offer(a);
    }
    inline void setDel(int t) {
        const int16_t* s=vw[0].s+PAD;
        vw[1].del[PAD+n-t]=vw[0].del[PAD+t]=cur[s[t]]=cur[K+s[t+1]]=arcOut[s[t]][s[t+1]];
    }
    // Swap the adjacent blocks of n1 and n2 jobs that start at index f of one view.
    // The long block moves in place, the short one through a buffer. Whole vectors are
    // copied, so the eight entries on both sides are saved and restored.
    static void swapView(View& w,int f,int n1,int n2) {
        struct Row { __m128i v[8]; };
        Row head,tail; Row tmp[K/16+2];
        auto get=[&w](int t,Row& r) {
            r.v[0]=_mm_loadu_si128((const __m128i*)(w.s+t)); r.v[1]=_mm_loadu_si128((const __m128i*)(w.del+t));
            r.v[2]=_mm_loadu_si128((const __m128i*)(w.th+t)); r.v[3]=_mm_loadu_si128((const __m128i*)(w.tl+t));
            r.v[4]=_mm_loadu_si128((const __m128i*)(w.o+t)); r.v[5]=_mm_loadu_si128((const __m128i*)(w.o+t+4));
            r.v[6]=_mm_loadu_si128((const __m128i*)(w.p+t)); r.v[7]=_mm_loadu_si128((const __m128i*)(w.p+t+4));
        };
        auto put=[&w](int t,const Row& r) {
            _mm_storeu_si128((__m128i*)(w.s+t),r.v[0]); _mm_storeu_si128((__m128i*)(w.del+t),r.v[1]);
            _mm_storeu_si128((__m128i*)(w.th+t),r.v[2]); _mm_storeu_si128((__m128i*)(w.tl+t),r.v[3]);
            _mm_storeu_si128((__m128i*)(w.o+t),r.v[4]); _mm_storeu_si128((__m128i*)(w.o+t+4),r.v[5]);
            _mm_storeu_si128((__m128i*)(w.p+t),r.v[6]); _mm_storeu_si128((__m128i*)(w.p+t+4),r.v[7]);
        };
        // A block that moves by d positions passes jobs with sums so, sp.
        auto move=[&w](int from,int d,int so,int sp) {
            const __m128i dd=_mm_set1_epi16(short(d)),vo=_mm_set1_epi32(so),vp=_mm_set1_epi32(sp);
            const int t=from,u=from+d;
            __m128i a=_mm_loadu_si128((const __m128i*)(w.s+t)),b=_mm_loadu_si128((const __m128i*)(w.del+t));
            __m128i c=_mm_loadu_si128((const __m128i*)(w.th+t)),e=_mm_loadu_si128((const __m128i*)(w.tl+t));
            _mm_storeu_si128((__m128i*)(w.s+u),a); _mm_storeu_si128((__m128i*)(w.del+u),b);
            _mm_storeu_si128((__m128i*)(w.th+u),_mm_add_epi16(c,dd)); _mm_storeu_si128((__m128i*)(w.tl+u),_mm_sub_epi16(e,dd));
            a=_mm_loadu_si128((const __m128i*)(w.o+t)); b=_mm_loadu_si128((const __m128i*)(w.o+t+4));
            c=_mm_loadu_si128((const __m128i*)(w.p+t)); e=_mm_loadu_si128((const __m128i*)(w.p+t+4));
            _mm_storeu_si128((__m128i*)(w.o+u),_mm_add_epi32(a,vo)); _mm_storeu_si128((__m128i*)(w.o+u+4),_mm_add_epi32(b,vo));
            _mm_storeu_si128((__m128i*)(w.p+u),_mm_add_epi32(c,vp)); _mm_storeu_si128((__m128i*)(w.p+u+4),_mm_add_epi32(e,vp));
        };
        auto shift=[](Row& r,int d,int so,int sp) {
            const __m128i dd=_mm_set1_epi16(short(d)),vo=_mm_set1_epi32(so),vp=_mm_set1_epi32(sp);
            r.v[2]=_mm_add_epi16(r.v[2],dd); r.v[3]=_mm_sub_epi16(r.v[3],dd);
            r.v[4]=_mm_add_epi32(r.v[4],vo); r.v[5]=_mm_add_epi32(r.v[5],vo);
            r.v[6]=_mm_add_epi32(r.v[6],vp); r.v[7]=_mm_add_epi32(r.v[7],vp);
        };
        const int o0=w.o[f-1],o1=w.o[f+n1-1],o2=w.o[f+n1+n2-1],p0=w.p[f-1],p1=w.p[f+n1-1],p2=w.p[f+n1+n2-1];
        get(f-8,head); get(f+n1+n2,tail);
        if(n1<=n2) {
            for(int t=0;t<n1;t+=8) { get(f+t,tmp[t>>3]); shift(tmp[t>>3],n2,o2-o1,p2-p1); }
            for(int t=0;t<n2;t+=8) move(f+n1+t,-n1,o0-o1,p0-p1);
            for(int t=0;t<n1;t+=8) put(f+n2+t,tmp[t>>3]);
        } else {
            for(int t=0;t<n2;t+=8) { get(f+n1+t,tmp[t>>3]); shift(tmp[t>>3],-n1,o0-o1,p0-p1); }
            for(int t=n1-8;t>-8;t-=8) move(f+t,n2,o2-o1,p2-p1);
            for(int t=0;t<n2;t+=8) if(t+8<=n2) put(f+t,tmp[t>>3]); else {
                // The moved block already sits right behind: write this vector around it.
                Row r; get(f+t,r);
                const int k=n2-t;
                const __m128i m16=_mm_loadu_si128((const __m128i*)(laneMask+8-k));
                const __m128i lo=_mm_unpacklo_epi16(m16,m16),hi=_mm_unpackhi_epi16(m16,m16);
                for(int j=0;j<8;j++) r.v[j]=_mm_blendv_epi8(r.v[j],tmp[t>>3].v[j],j<4?m16:j&1?hi:lo);
                put(f+t,r);
            }
        }
        put(f+n1+n2,tail); put(f-8,head);
    }
    // Swap blocks (p,q] and (q,r].
    void rotateBlocks(int p,int q,int r) {
        const int dm=mat[0][vw[0].s[PAD+p]][vw[0].s[PAD+q+1]],dc=mat[0][vw[0].s[PAD+r]][vw[0].s[PAD+p+1]],de=mat[0][vw[0].s[PAD+q]][vw[0].s[PAD+r+1]];
        for(int d=0;d<2;d++) {
            View& w=vw[d];
            const int f=PAD+1+(d?n-r:p),n1=d?r-q:q-p,n2=d?q-p:r-q;
            swapView(w,f,n1,n2);
            if(!d) { const int16_t* s=w.s+f; cur[s[-1]]=cur[K+s[0]]=int16_t(dm); cur[s[n2-1]]=cur[K+s[n2]]=int16_t(dc); cur[s[n1+n2-1]]=cur[K+s[n1+n2]]=int16_t(de); }
            w.del[f-1]=int16_t(d?de:dm); w.del[f+n2-1]=int16_t(dc); w.del[f+n1+n2-1]=int16_t(d?dm:de);
        }
        const int16_t* s=vw[0].s+PAD;
        for(int t=p+1;t<=r;t++) pos[s[t]]=int16_t(t);
        tables(p+1,r);
    }
    void applyMove(Move m) {
        if(m.j+1==m.k) { rotateBlocks(m.i-1,m.j,m.l); return; }
        int16_t tmp[K],*s=vw[0].s+PAD; int c=0;
        for(int t=m.k;t<=m.l;t++) tmp[c++]=s[t];
        for(int t=m.j+1;t<m.k;t++) tmp[c++]=s[t];
        for(int t=m.i;t<=m.j;t++) tmp[c++]=s[t];
        copy(tmp,tmp+c,s+m.i);
        rebuild(m.i,m.l);
        for(int t=m.i-1;t<=m.l;t++) setDel(t);
    }
    // Largest value of T[p..q], 0 if empty (all stored values are positive).
    static inline __m128i rangeMax(const int16_t* T,int p,int q) {
        __m128i m=_mm_setzero_si128();
        for(;p+7<=q;p+=8) m=_mm_max_epi16(m,_mm_loadu_si128((const __m128i*)(T+p)));
        int k=q-p+1; if(k<0) k=0;
        __m128i last=_mm_and_si128(_mm_loadu_si128((const __m128i*)(T+p)),_mm_loadu_si128((const __m128i*)(laneMask+8-k)));
        return _mm_max_epi16(m,last);
    }
    static inline int hmax(__m128i m) {
        return 0xffff^_mm_extract_epi16(_mm_minpos_epu16(_mm_xor_si128(m,_mm_set1_epi16(-1))),0);
    }
    // Third cuts are r+1..r+8 in view dir; bit j-1 of ok marks the feasible ones. e is the
    // far end of the block between the two fixed cuts: r=b,e=a outside, r=a,e=b inside.
    struct Task { int16_t r,e; uint8_t dir,ok; uint16_t noise; Link arc; int16_t base,a,b; };
    // Arc x->y joins forward cuts a=pos[x] and b=pos[y]-1. In view dir they are e and r; no branch on dir.
    inline void ends(int a,int b,Task& t) const {
        const int m=-int(t.dir);
        t.e=int16_t(a^((a^(n-b))&m)); t.r=int16_t(b^((b^(n-a))&m));
    }
    inline int outside(int a,int b,Task& t) const { // a<b
        const int dir=t.dir,len=b-a,r=t.r;
        __m128i y=_mm_loadu_si128((const __m128i*)(vw[dir].tl+PAD+r+1));
        int bad=_mm_movemask_epi8(_mm_packs_epi16(_mm_or_si128(_mm_cmpgt_epi16(y,_mm_set1_epi16(short(SL-len))),
            _mm_cmpgt_epi16(*(const __m128i*)tight[dir][PAD+r],_mm_set1_epi16(t.e))),_mm_setzero_si128()));
        bad|=1<<min(limV[dir]-r,8);
        return t.ok=uint8_t((bad&-bad)-1);
    }
    inline int inside(int a,int b,Task& t) const { // a<b, called with the cuts swapped
        const __m128i iota=_mm_setr_epi16(1,2,3,4,5,6,7,8);
        const int dir=t.dir,len=b-a,r=t.r;
        __m128i h=_mm_loadu_si128((const __m128i*)(vw[dir].th+PAD+r+1));
        h=_mm_max_epi16(h,_mm_slli_si128(h,2)); h=_mm_max_epi16(h,_mm_slli_si128(h,4)); h=_mm_max_epi16(h,_mm_slli_si128(h,8));
        const int k=min(len-1,8);
        __m128i l=_mm_and_si128(_mm_loadu_si128((const __m128i*)(vw[dir].tl+PAD+r+2)),_mm_loadu_si128((const __m128i*)(laneMask+8-k)));
        l=_mm_max_epi16(l,_mm_srli_si128(l,2)); l=_mm_max_epi16(l,_mm_srli_si128(l,4)); l=_mm_max_epi16(l,_mm_srli_si128(l,8));
        __m128i bad=_mm_or_si128(_mm_cmpgt_epi16(h,_mm_add_epi16(iota,_mm_set1_epi16(short(SL-len)))),
                                 _mm_cmpgt_epi16(l,_mm_sub_epi16(_mm_set1_epi16(SL),iota)));
        // The part of the longer block beyond the eight candidate cuts.
        bad=_mm_or_si128(bad,_mm_cmpgt_epi16(*(const __m128i*)tight[1-dir][PAD+n-9-r],_mm_set1_epi16(short(n-t.e))));
        int bits=_mm_movemask_epi8(_mm_packs_epi16(bad,_mm_setzero_si128()));
        return t.ok=uint8_t(~bits&((1<<k)-1));
    }
    inline bool redo(Task& t) const {
        int a=pos[t.arc.x],b=pos[t.arc.y]-1;
        t.base=int16_t(arcOut[t.arc.x][t.arc.y]-cur[t.arc.x]-cur[K+t.arc.y]);
        ends(a,b,t);
        return a<b ? outside(a,b,t) : a>b ? inside(b,a,t) : 0;
    }
    // True if no arc runs from (p,q] to (q,r].
    bool independent(int p,int q,int r) const {
        const int16_t* s=vw[0].s+PAD;
        const int d=q-p<=r-q?0:1,step=d?1:-1,lo=(d?p:q)+1; const unsigned w=unsigned(d?q-p:r-q);
        for(int t=d?q+1:q,e=d?r+1:p;t!=e;t+=step) {
            const int x=s[t]; const uint16_t* a=four[d][x];
            if((unsigned(pos[a[0]]-lo)<w)|(unsigned(pos[a[1]]-lo)<w)|(unsigned(pos[a[2]]-lo)<w)|(unsigned(pos[a[3]]-lo)<w)) return false;
            for(int k=first[d][x]+4,e1=first[d][x+1];k<e1;k++) if(unsigned(pos[adj[d][k]]-lo)<w) return false;
        }
        return true;
    }
    double old,Tn; float costK,Tq,roomF;
    double energy(int g,int r,ll c) const { return objective(g,r,c)-biasB*double(c); }
    void setT(double T) { Tn=T; Tq=float(T*refZ/quantum); costK=float((invB+biasB)*refZ/quantum); setRoom(); }
    // Slightly generous: the exact budget test follows.
    void setRoom() { roomF=soft?1e30f:float(double(B-v.c)*costK+1); }
    void run(double temp,double finish,double until,double start);

    // Score the feasible cuts of one task; apply the first accepted one.
    inline bool eval(const Task& t) {
        const View& w=vw[t.dir];
        const int16_t (*out)[512]=mat[t.dir],(*in)[512]=mat[t.dir^1];
        const int16_t* s=w.s+PAD; const int32_t *o=w.o+PAD,*p=w.p+PAD;
        const int r=t.r,f=t.e;
        const int16_t *r1=out[s[r]],*r2=in[s[f+1]];
        const int base=t.base; // out[s[f]][s[r+1]]-del[r]-del[f]
        const float A=float(p[r]-p[f])*costK,C=float(o[r]-o[f])*costK;
        const int16_t* q=s+r+1;
        int x0=q[0],x1=q[1],x2=q[2],x3=q[3],x4=q[4],x5=q[5],x6=q[6],x7=q[7],x8=q[8];
        // Each load takes two entries, the unpacks keep the first.
        auto at2=[](const int16_t* a) { int32_t x; memcpy(&x,a,4); return _mm_cvtsi32_si128(x); };
        auto take=[&](const int16_t* a,int i0,int i1,int i2,int i3,int i4,int i5,int i6,int i7) {
            return _mm_unpacklo_epi64(_mm_unpacklo_epi32(_mm_unpacklo_epi16(at2(a+i0),at2(a+i1)),_mm_unpacklo_epi16(at2(a+i2),at2(a+i3))),
                                      _mm_unpacklo_epi32(_mm_unpacklo_epi16(at2(a+i4),at2(a+i5)),_mm_unpacklo_epi16(at2(a+i6),at2(a+i7))));
        };
        __m128i e=_mm_add_epi16(take(r2,x0,x1,x2,x3,x4,x5,x6,x7),take(r1,x1,x2,x3,x4,x5,x6,x7,x8));
        e=_mm_sub_epi16(e,_mm_loadu_si128((const __m128i*)(w.del+PAD+r+1)));
        const __m128 vb=_mm_cvtepi32_ps(_mm_set1_epi32(base)),va=_mm_set1_ps(A),vc=_mm_set1_ps(C),vt=_mm_set1_ps(Tq);
        const __m128i o0=_mm_set1_epi32(o[r]),p0=_mm_set1_epi32(p[r]);
        const float* nz=noiseF+t.noise;
        const __m128 room=_mm_set1_ps(roomF);
        auto half=[&](__m128i e32,int k) {
            __m128 val=_mm_add_ps(_mm_cvtepi32_ps(e32),vb);
            __m128 dO=_mm_cvtepi32_ps(_mm_sub_epi32(_mm_loadu_si128((const __m128i*)(o+r+1+k)),o0));
            __m128 dP=_mm_cvtepi32_ps(_mm_sub_epi32(_mm_loadu_si128((const __m128i*)(p+r+1+k)),p0));
            __m128 cost=_mm_sub_ps(_mm_mul_ps(dO,va),_mm_mul_ps(dP,vc));
            val=_mm_add_ps(_mm_sub_ps(val,cost),_mm_mul_ps(vt,_mm_loadu_ps(nz+k)));
            return _mm_movemask_ps(_mm_or_ps(val,_mm_cmpgt_ps(cost,room)));
        };
        int neg=half(_mm_cvtepi16_epi32(e),0)|half(_mm_cvtepi16_epi32(_mm_srli_si128(e,8)),4)<<4;
        for(int m=~neg&t.ok;m;m&=m-1) {
            int j=__builtin_ctz(unsigned(m)),c=r+1+j;
            int x=min(r,f),z=max(c,f),y=r+f+c-x-z; const int md=-int(t.dir); // cuts of this view, then forward
            { const int x1=n-z,z1=n-x; x^=(x^x1)&md; z^=(z^z1)&md; y^=(y^(n-y))&md; }
            if(!independent(x,y,z)) continue;
            if(tryApply({x+1,y,y+1,z},-Tn*double(nz[j]))) return true;
        }
        return false;
    }
    // Exact evaluation of a legal move.
    bool tryApply(Move m,double limit) {
        const int16_t* s=vw[0].s+PAD; const int32_t *o=vw[0].o+PAD,*p=vw[0].p+PAD;
        int ox=o[m.j]-o[m.i-1],px=p[m.j]-p[m.i-1],oy=o[m.l]-o[m.k-1],py=p[m.l]-p[m.k-1];
        ll dc=ll(oy)*px-ll(ox)*py;
        int g=0,r=0;
        auto add=[&](int a,int b) { uint32_t e=packed[a][b]; g+=int(e&0xfffff); r+=int(e>>20); };
        auto sub=[&](int t) { uint32_t e=packed[s[t]][s[t+1]]; g-=int(e&0xfffff); r-=int(e>>20); };
        sub(m.i-1); sub(m.j); sub(m.l);
        add(s[m.i-1],s[m.k]); add(s[m.j],s[m.l+1]);
        if(m.j+1<m.k) {
            int om=o[m.k-1]-o[m.j],pm=p[m.k-1]-p[m.j];
            dc+=ll(om)*(px-py)+ll(pm)*(oy-ox);
            sub(m.k-1); add(s[m.l],s[m.j+1]); add(s[m.k-1],s[m.i]);
        } else add(s[m.l],s[m.i]);
        if(v.c+dc>B && !soft) return false;
        double x=double(g)/max(1,Q+v.g),gain;
        if(fabs(x)<0.02 && Q+v.g>0) gain=x*(1-x*(0.5-x*(1.0/3-x*(0.25-x*0.2))))-(invB+biasB)*double(dc)-0.000002*r;
        else gain=energy(v.g+g,v.r+r,v.c+dc)-old;
        if(defects) {
            const int a=s[m.i-1],b=s[m.i],c=s[m.j],d=s[m.j+1],e=s[m.k-1],f=s[m.k],h=s[m.l],q=s[m.l+1];
            double z=bonus(a,f)+bonus(c,q)-bonus(a,b)-bonus(c,d)-bonus(h,q);
            z+=m.j+1<m.k ? bonus(h,d)+bonus(e,b)-bonus(e,f) : bonus(h,b);
            gain+=z/refZ;
        }
        if(gain<limit) return false;
        applyMove(m); ++nApplied;
        v.c+=dc; v.g+=g; v.r+=r; old=energy(v.g,v.r,v.c);
        setRoom();
        if(old+biasB*double(v.c)>pool.score+1e-14 && v.c<=B) offer();
        return true;
    }
    inline int near1(int rev,int x) {
        int k=count[rev][x];
        if(k==LIST) return near[rev][x][slotTab[r32()&255]];
        if(!k) return 0;
        int j=rn(k); return near[rev][x][rn(j+1)];
    }
    // Moves around arc u->v that the near scan does not cover: exchanges, and rotations
    // whose third cut comes from a candidate arc of another broken end.
    inline bool guidedMove(int u,int v,Move& m) {
        const int16_t* s=vw[0].s+PAD;
        const uint32_t h=r32();
        int i=pos[u],j=pos[v];
        if(i+1==j) return false;
        const int type=scale(h,6); const bool coin=h&1;
        if(type<2) {
            int p=coin?i:j,q=coin?j-1:i+1;
            if(q<1 || q>n) return false;
            m=exchange(min(p,q),max(p,q));
        } else if(i<j) {
            if(coin) {
                int l=pos[near1(1,s[i+1])];
                if(l<j) return false;
                m={i+1,j-1,j,l};
            } else {
                int q=pos[near1(0,s[j-1])];
                if(!q || q>i) return false;
                m={q,i,i+1,j-1};
            }
        } else {
            int t=coin?pos[near1(1,s[i+1])]:pos[near1(0,s[j-1])]-1;
            if(t<j || t>=i) return false;
            m={j,t,t+1,i};
        }
        return true;
    }
    inline bool windowMove(int x,Move& m) {
        int p=pos[x],type=24+rn(76);
        if(type<37) {
            int j=jl[x]+rn(jh[x]-jl[x]+1);
            if(j==p) return false;
            m=type<=28?relocate(p,j):exchange(min(p,j),max(p,j));
            return true;
        }
        int w=type<68?8:type<86?22:59;
        int q=clampInt(p+rn(w+w)-w+int(r32()&1),1,n);
        if(q==p) return false;
        int i=min(p,q),l=max(p,q),d=l-i,op=rn(10);
        if(op<2) m=relocate(p,q);
        else if(op<4) m=exchange(i,l);
        else if(op<8) { int j=i+rn(d); m={i,j,j+1,l}; }
        else { int a=1+rn(min((d+1)/2,6)),b=op==8?a:1+rn(d+1-a); m={i,i+a-1,l-b+1,l}; }
        return true;
    }
    bool legal(Move m) const {
        const int16_t *s=vw[0].s+PAD,*h=vw[0].th+PAD,*w=vw[0].tl+PAD;
        const int L1=m.j-m.i+1,L2=m.l-m.k+1,gap=m.k-m.j-1;
        if(hmax(rangeMax(h,m.i,m.j))>SL-L2-gap || hmax(rangeMax(w,m.k,m.l))>SL-L1-gap) return false;
        if(!gap) return independent(m.i-1,m.j,m.l);
        int shift=L2-L1;
        if(shift>0) { if(hmax(rangeMax(h,m.j+1,m.k-1))>SL-shift) return false; }
        else if(shift<0) { if(hmax(rangeMax(w,m.j+1,m.k-1))>SL+shift) return false; }
        for(int t=m.i;t<=m.j;t++) for(int k=first[0][s[t]],e=first[0][s[t]+1];k<e;k++) {
            int x=pos[adj[0][k]]; if(x>m.j && x<=m.l) return false;
        }
        for(int t=m.k;t<=m.l;t++) for(int k=first[1][s[t]],e=first[1][s[t]+1];k<e;k++) {
            int x=pos[adj[1][k]]; if(x>m.j && x<m.k) return false;
        }
        return true;
    }
    inline void single(int u,int v) {
        Move m;
        if(u|v ? !guidedMove(u,v,m) : !windowMove(mob[rn(mobs)],m)) return;
        const int16_t *s=vw[0].s+PAD,*d=vw[0].del+PAD;
        if(vw[0].th[PAD+m.i]>SL-(m.l-m.j) || vw[0].tl[PAD+m.l]>SL-(m.k-m.i)) return;
        const int32_t *o=vw[0].o+PAD,*p=vw[0].p+PAD;
        int e=arcOut[s[m.i-1]][s[m.k]]+arcOut[s[m.j]][s[m.l+1]]-d[m.i-1]-d[m.j]-d[m.l];
        int ox=o[m.j]-o[m.i-1],px=p[m.j]-p[m.i-1],oy=o[m.l]-o[m.k-1],py=p[m.l]-p[m.k-1];
        double dc=double(oy)*px-double(ox)*py;
        if(m.j+1<m.k) {
            e+=arcOut[s[m.l]][s[m.j+1]]+arcOut[s[m.k-1]][s[m.i]]-d[m.k-1];
            dc+=double(o[m.k-1]-o[m.j])*(px-py)+double(p[m.k-1]-p[m.j])*(oy-ox);
        } else e+=arcOut[s[m.l]][s[m.i]];
        float nz=noiseF[r32()&4095];
        if(double(e)-dc*costK+double(Tq)*nz<0) return;
        if(!legal(m)) return;
        tryApply(m,-Tn*double(nz));
    }
} core;

void Core::run(double temp,double finish,double until,double start) {
    const double rate=log(finish/temp)/(until-start);
    const bool local=lbC!=0 || rbC!=n;
    old=energy(v.g,v.r,v.c);
    constexpr int MAXB=64; const int BATCH=int(BATCHK),SING=local?0:int(NSING);
    double thr=-2,credit=0; const double share=local?0:GSH;
    Task task[MAXB]; uint8_t raw[2][MAXB+1],alive[MAXB+1]; // records of the passing draws, outside and inside, feasible
    double next=start+RELAB; int over=0,polls=0;
    while(true) {
        double now=elapsed();
        if(now>=until) break;
        if(now>=next) { Route z; store(z); load(z,lbC,rbC); next=now+RELAB; }
        const int off=rn(int(arcs.size())); const int16_t* V=&drawV[off]; const uint16_t *X=&drawX[off],*Y=&drawY[off];
        double T=temp*exp(rate*(now-start));
        if(fabs((Q+v.g)/refZ-1)>min(0.03,QTOL*T)) quantize();
        if(soft) {
            over+=v.c>B;
            if(++polls==16) {
                biasB=max(floorB,(invB+biasB)*exp((over/16.0-OVER)*OGAIN)-invB);
                over=polls=0; old=energy(v.g,v.r,v.c);
            }
        }
        setT(T);
        // Pass thresholds with an exponential tail, reshuffled by a random offset.
        alignas(16) int16_t bar[512+8];
        {
            const float* z=noiseF+rn(4096-512);
            const __m128 a=_mm_set1_ps(float(thr*Tq)),b=_mm_set1_ps(float(KAP*Tq));
            auto f=[&](int j) { return _mm_cvtps_epi32(_mm_sub_ps(a,_mm_mul_ps(b,_mm_loadu_ps(z+j)))); };
            for(int j=0;j<520;j+=8) _mm_store_si128((__m128i*)(bar+j),_mm_packs_epi32(f(j),f(j+4)));
        }
        nDrawn+=1024;
        int passed=0;
        const int rounds=1024/BATCH;
        for(int it=0;it<rounds;it++,V+=BATCH,X+=BATCH,Y+=BATCH) {
            if(at>1024-BATCH) refill();
            int cnt=0,nr[2]={0,0};
            // Arc value minus the values of the two route arcs it would replace beside its
            // ends, against random thresholds. Hopeless draws end here.
            const uint32_t* h=rb+at; at+=BATCH;
            alignas(16) int16_t val[MAXB]; uint8_t list[MAXB+8]; int np=0;
            for(int k=0;k<BATCH;k++) val[k]=int16_t(cur[X[k]]+cur[Y[k]]);
            for(int k=0;k<BATCH;k+=8) {
                const __m128i w=_mm_sub_epi16(_mm_loadu_si128((const __m128i*)(V+k)),_mm_load_si128((const __m128i*)(val+k)));
                _mm_store_si128((__m128i*)(val+k),w);
                const int bits=_mm_movemask_epi8(_mm_packs_epi16(_mm_cmpgt_epi16(w,_mm_loadu_si128((const __m128i*)(bar+(h[k]>>5&511)))),_mm_setzero_si128()));
                _mm_storel_epi64((__m128i*)(list+np),_mm_add_epi8(_mm_loadl_epi64((const __m128i*)squeeze[bits]),_mm_set1_epi8(char(k))));
                np+=__builtin_popcount(unsigned(bits));
            }
            passed+=np;
            for(int q=0;q<np;q++) {
                const int k=list[q];
                Task& t=task[q]; t.arc=Link{X[k],uint16_t(Y[k]-K)}; t.base=val[k];
                const int a=pos[t.arc.x],b=pos[t.arc.y]-1;
                t.dir=h[k]&1; t.noise=(h[k]>>1)&4095; t.a=int16_t(a); t.b=int16_t(b); ends(a,b,t);
                raw[0][nr[0]]=raw[1][nr[1]]=uint8_t(q);
                nr[0]+=a<b; nr[1]+=a>b;
            }
            for(int k=0;k<nr[0];k++) { Task& t=task[raw[0][k]]; alive[cnt]=raw[0][k]; cnt+=outside(t.a,t.b,t)!=0; }
            for(int k=0;k<nr[1];k++) { Task& t=task[raw[1][k]]; alive[cnt]=raw[1][k]; cnt+=inside(t.b,t.a,t)!=0; }
            bool stale=false;
            for(int k=0;k<cnt;k++) {
                Task& t=task[alive[k]];
                if(stale && !redo(t)) continue;
                stale|=eval(t);
            }
            for(double& c=credit;c>=1;c--) {
                int q=nr[0]?raw[0][rn(nr[0])]:raw[1][0];
                if(nr[1] && rn(nr[0]+nr[1])>=nr[0]) q=raw[1][rn(nr[1])];
                if(nr[0]+nr[1]) single(task[q].arc.x,task[q].arc.y);
            }
            credit+=share*(nr[0]+nr[1]);
            for(int k=0;k<SING;k++) single(0,0);
        }
        thr+=max(-0.7,min(0.7,0.5*(passed/(FPASS*rounds*BATCH)-1)));
    }
}
void improve(Route& z,double temp,double finish,double until,int lb=0,int rb=n) {
    temp*=TMUL; finish*=TMUL;
    double start=elapsed();
    if(start>=until || mobile.size()<2) return;
    core.load(z,lb,rb);
    if(arcs.empty()) return;
    core.run(temp,finish,until,start);
    core.store(z);
}

// Near a binding budget, permit short excursions with a separate penalty.
// No over-budget route can enter best or replace the safe copy.
void binding(Route& z,double temp,double finish,double until) {
    struct Restore { int v; ~Restore() { guidedShare=v; } } restore{guidedShare};
    guidedShare=24;
    double start=elapsed();
    if(start>=until || mobile.size()<2) return;
    double rate=log(finish/temp)/(until-start);
    double old=objective(z.v.g,z.v.r,z.v.c);
    double reciprocal=1.0/max(1,Q+z.v.g);
    double penalty=double(pool.minCost)>0.99999*double(B)?500:20;
    int side=0,batches=0;
    while(true) {
        double now=elapsed();
        if(now>=until) break;
        double T=temp*exp(rate*(now-start));
        for(int step=0;step<512;step++) {
            Move m;
            if(!fastProposal(z,m) || !z.endsFit(m)) continue;
            ll dc=z.deltaCost(m),c=z.v.c+dc;
            Edge e=z.deltaEdges(m);
            double limit=-T*noiseTable[random32()&16383u];
            double extra=penalty*invB*double(dc+max(0LL,c-B)-max(0LL,z.v.c-B));
            // Concavity gives log(1+dG/(Q+G)) <= dG/(Q+G).
            // Use that upper bound only for early rejection.
            double ub=reciprocal*e.g-invB*double(dc)-0.000002*e.r-extra;
            if(ub<limit || !z.legal(m)) continue;
            double s=objective(z.v.g+e.g,z.v.r+e.r,c);
            if(s-old-extra<limit) continue;
            z.apply(m,dc,e);
            old=s;
            reciprocal=1.0/max(1,Q+z.v.g);
            if(c<=B && s>pool.score+1e-14) pool.offer(z.a);
        }
        side+=z.v.c>B;
        if(++batches==32) {
            penalty=max(0.0,min(1e7,penalty*exp((side-15)*0.012)));
            side=batches=0;
        }
    }
}

// Probe for a path of uniformly strong edges. A single path can omit
// only one incoming and one outgoing edge, so the second-lowest row and
// column maxima bound its minimum edge. This probe never prunes recovery.
static double edgeVal[K][K];
struct Probe {
    int hist[K]={},d[K]={},visits=0,found=0,rev=0;
    double until,threshold;
    Order a{};
    pair<double,int> cand[K][K];
    bool dfs(int t,int last) {
        if((visits++&15)==0 && elapsed()>=until) return true;
        if(t>n) {
            pool.offer(a);
            return ++found>=6;
        }
        int lim=cutoff(t,hist),len=0;
        const int *h=due[rev],*r=releaseAt[rev];
        for(int x=1;x<=n;x++) if(!d[x] && r[x]<=t && h[x]>=t && h[x]<=lim) {
            double w=rev ? edgeVal[x][last] : edgeVal[last][x];
            if(last && w<threshold) continue;
            double slack=double(h[x]-t)/n;
            cand[t][len++]={slack*0.45-w,x};
        }
        sort(cand[t],cand[t]+len);
        for(int i=0;i<len;i++) {
            int x=cand[t][i].second;
            a[rev ? n+1-t : t]=x;
            d[x]=-1; --hist[h[x]];
            for(int y:(rev?pre[x]:suc[x])) --d[y];
            bool stop=dfs(t+1,x);
            for(int y:(rev?pre[x]:suc[x])) ++d[y];
            d[x]=0; ++hist[h[x]];
            if(stop) return true;
        }
        return false;
    }
    void run(const Route& z,double sd,double finish) {
        double in[K],out[K],weight=1.0/max(1,z.v.g+Q);
        fill(in,in+n+1,-1e50);fill(out,out+n+1,-1e50);
        for(int i=1;i<=n;i++) for(int j=1;j<=n;j++) {
            Edge e=edge[i][j];
            double w=edgeVal[i][j]=(e.g*weight-0.000002*e.r)/sd;
            if(i==j || reach[j][i] || hi[i]+1<lo[j] || lo[i]>=hi[j]) continue;
            in[j]=max(in[j],w); out[i]=max(out[i],w);
        }
        sort(in+1,in+n+1);sort(out+1,out+n+1);
        double cap=min(in[2],out[2]);
        if(cap< -1e30) return;
        for(int v=0;v<6;v++) {
            rev=v%2;
            double time=elapsed();
            if(time>=finish) break;
            until=time+(finish-time)/(6-v);
            threshold=cap-0.38*(v/2);
            visits=found=0;
            fill(hist,hist+K,0);
            for(int x=1;x<=n;x++) {d[x]=degree[rev][x]; ++hist[due[rev][x]];}
            dfs(1,0);
        }
    }
} probe;

// Directed assignment relaxation with a dummy vertex for the two endpoints.
// A cycle cover is only a seed. Removing the dummy and checking all constraints
// are mandatory even if every individual edge was admissible.
static double assignment[K][K];
bool cover(double until) {
    const int N=n+1;
    double u[K]={},v[K]={},d[K];
    int p[K]={},way[K]={},link[K]={},part[K];
    for(int i=0;i<=n;i++) for(int j=0;j<=n;j++) {
        bool ok=i!=j;
        if(!i) ok=ok && lo[j]==1;
        else if(!j) ok=hi[i]==n;
        else {
            ok=ok && lo[i]<hi[j] && hi[i]+1>=lo[j] && !reach[j][i];
            if(ok && reach[i][j]) for(int w:pre[j]) if(reach[i][w]) { ok=false; break; }
        }
        assignment[i][j]=ok ? -edgeVal[i][j] : 1e12;
    }
    for(int a=1;a<=N;a++) {
        double inf=1e30;
        fill(d+1,d+N+1,inf);
        bool seen[K]={};
        p[0]=a;
        int col=0;
        do {
            if(elapsed()>=until) return false;
            seen[col]=true;
            int row=p[col],next=0;
            double delta=inf;
            for(int j=1;j<=N;j++) if(!seen[j]) {
                double x=assignment[row-1][j-1]-u[row]-v[j];
                if(x<d[j]) d[j]=x,way[j]=col;
                if(d[j]<delta || (d[j]==delta && !p[j])) delta=d[j],next=j;
            }
            for(int j=0;j<=N;j++) {
                if(seen[j]) u[p[j]]+=delta,v[j]-=delta;
                else d[j]-=delta;
            }
            col=next;
        } while(p[col]);
        do {
            int prev=way[col]; p[col]=p[prev]; col=prev;
        } while(col);
    }
    for(int j=1;j<=N;j++) link[p[j]-1]=j-1;
    while(true) {
        fill(part,part+N,-1);
        int count=0;
        for(int x=0;x<=n;x++) if(part[x]<0) {
            for(int y=x;part[y]<0;y=link[y]) part[y]=count;
            ++count;
        }
        if(count==1) break;
        if(elapsed()>=until) return false;
        double low=1e10;
        int a=-1,b=-1;
        for(int x=1;x<=n;x++) for(int y=0;y<x;y++) if(part[x]!=part[y]) {
            double loss=assignment[x][link[y]]+assignment[y][link[x]]
                       -assignment[x][link[x]]-assignment[y][link[y]];
            if(loss<low) low=loss,a=x,b=y;
        }
        if(a<0) return false;
        swap(link[a],link[b]);
    }
    Order route{};
    for(int i=1;i<=n;i++) route[i]=link[route[i-1]];
    Value val;
    if(!check(route,val)) return false;
    pool.offer(route);
    return true;
}

// Reheat overlapping intervals independently. A failed trial never
// erases improvements obtained in another part of the route.
void tiles(Route& z,double scale,int pass,double until) {
    int parts=max(2,min(6,n/83));
    int width=(n+parts-1)/parts, count=2*parts-1;
    for(int j=0;j<count;j++) {
        double now=elapsed();
        if(now>=until) break;
        int p=j<parts ? j*2 : (j-parts)*2+1;
        if(pass&1) p=count-1-p;
        int lb=(n-width)*p/(count-1);
        z.load(pool.best);
        improve(z,scale*(pass==2?0.31:0.24),scale*0.058,
                now+(until-now)/(count-j),lb,lb+width);
    }
}
KNOB(SCH,1)
KNOB(F0,0.98)    // end of the global anneal
KNOB(HS,0.45)     // first temperature, in units of 1.4*scale
TUNE(A0,0.02) TUNE(A1,0.00085)  // target share of applied draws, start and end
KNOB(AH,0.003) KNOB(AE,0.0006) // the same for the window reheats
TUNE(SLP,3.5) TUNE(CHN,40) TUNE(BS,0.38) KNOB(SU,0.985)
KNOB(SOFT,0.995) // the budget is priced, not walled, once the best route uses this share of it
KNOB(OV,0.3) KNOB(OG,0.02) // target share of time above the budget, speed of the price
KNOB(BB,1) KNOB(GS,1.8)
KNOB(W0,100) KNOB(W1,100) KNOB(TD,20)
TUNE(FN,90)      // usable arcs per job above the first arc value floor (0: no floor)
TUNE(DN,0.06) TUNE(DG,2.3) KNOB(DH,0.3) // wanted share of floor arcs, its decay, gain of the controller
TUNE(FE,0.91) TUNE(FR,1.4) // the floor holds until this share of the anneal, then sinks by FR per chunk
KNOB(RN,260)     // two independent runs up to this size
TUNE(BQ,0.4)     // from this share of the anneal on the cost bias sinks linearly to zero
struct Curve { double T,A; }; static Curve curve[256]; static int curveN=0;
// Temperature at which the cooling run applied a share a of its draws.
double tempAt(double a) {
    for(int i=1;i<curveN;i++) if(curve[i].A<=a) {
        double x0=log(curve[i-1].A),x1=log(curve[i].A);
        double f=x0-x1>1e-9?(x0-log(a))/(x0-x1):0; f=max(0.0,min(1.0,f));
        return exp(log(curve[i-1].T)+f*(log(curve[i].T)-log(curve[i-1].T)));
    }
    return curve[curveN-1].T;
}
void segment(Route& z,double t0,double t1,double until,int lb=0,int rb=n) {
    double start=elapsed();
    if(start>=until) return;
    core.load(z,lb,rb); core.nApplied=core.nDrawn=0;
    if(arcs.empty()) return;
    core.run(t0,t1,until,start);
    core.store(z);
}
// Beam over positions with potentials fitted to sampled routes. Needs the globals of the solver (n, L0, Q, B, O, P, W, edge, lo, hi, pre, suc, rankOf, elapsed).
// Use: bm::init() once; bm::add(a) per sampled route (1-based Order); bm::fit(tau); bm::search(until,passes,best) or bm::run(until,width,best,dw).
// best holds a start route or zeros and is replaced only by a better one.
KNOB(QC,1.5)     // weight of the pair term
KNOB(QT,0.02)    // smallest expected number of arcs that makes a pair
KNOB(HU,0.4)     // weight of the price of an open job
KNOB(BDW,0)      // half window of the last pass around the best route
KNOB(BSL,0)      // slope of the width over the positions, positive: wide at the start
KNOB(BET,0.2)    // step of the price correction between passes
namespace bm {
constexpr int M=512;
float vb[M][M],mo[M][M]; // share of open jobs after each layer: beam population, samples
using u64=uint64_t;
struct alignas(16) State { u64 b[8],h; double v; int T,PR,last,node,chk; };
struct Cand { u64 h; float r; int par,job; };
struct Node { int par,job; };
constexpr int NB=104; // the expected arcs of a job sum to 2, so at most 2/QT partners
float F[M][M],pw[M][NB]; int pj[M][NB],pn[M]; double q0; // expected arcs of the model, pairs of jobs with their weights
alignas(16) float w[M][M],KK[M][M],fO[M],X[M],H[M][M],D[M][M],q[M][M],N[M][M],sub[M][M],dt[64][256];
double Tb[M],PRb[M],tau,unitF;
alignas(16) u64 preM[M][8]; u64 winM[M][8],hiM[M][8],Z[M],Z2[M];
int id[M],o[M],pr[M],lo2[M],hi2[M],lo3[M],hi3[M],byD[M],nw,cnt[M][M],samples;
ll sumG;
void init() {
    nw=(n+63)/64;
    for(int x=1;x<=n;x++) { int i=rankOf[x]; id[i]=x; o[i]=O[x]; pr[i]=P[x]; lo2[i]=lo[x]; hi2[i]=hi[x]; fO[i]=float(O[x]*invB); }
    for(int x=1;x<=n;x++) { int i=rankOf[x]; memset(preM[i],0,64); for(int y:pre[x]) preM[i][rankOf[y]>>6]|=1ull<<(rankOf[y]&63); }
    u64 s=88172645463325252ull; for(int i=0;i<2*n;i++) { s^=s<<13; s^=s>>7; s^=s<<17; (i<n?Z[i]:Z2[i-n])=s*0x2545F4914F6CDD1Dull; }
}
void clear() { samples=0; sumG=0; memset(cnt,0,sizeof cnt); }
void add(const Order& a) { samples++; for(int k=1;k<=n;k++) { cnt[k][rankOf[a[k]]]++; if(k>1) sumG+=edge[a[k-1]][a[k]].g; } }
// Marginals of the samples -> chain model with exactly these marginals. Each pair of neighbouring layers is one small Sinkhorn problem.
double fit(double t,int its=30,int SM=4) {
    tau=t; const double z=1.0/(Q+double(sumG)/samples); unitF=1000*z; double wm=-1e9;
    for(int x=1;x<=n;x++) for(int y=1;y<=n;y++) { double e=edge[x][y].g*z-0.000002*edge[x][y].r; w[rankOf[x]][rankOf[y]]=float(e); wm=max(wm,e); }
    for(int i=0;i<n;i++) { for(int j=0;j<n;j++) KK[i][j]=i==j||(preM[i][j>>6]>>(j&63)&1)?0:exp(float((w[i][j]-wm)/tau)); }
    memset(q,0,sizeof q); memset(F,0,sizeof F);
    for(int k=1;k<=n;k++) for(int j=0;j<n;j++) if(cnt[k][j]) for(int d=-SM;d<=SM;d++) { int p=k+d; if(p>=lo2[j]&&p<=hi2[j]) q[p][j]+=float(cnt[k][j]*(SM+1-abs(d))); }
    for(int k=0;k<6;k++) {
        float s[M]={}; for(int p=1;p<=n;p++) for(int j=0;j<n;j++) s[j]+=q[p][j];
        for(int j=0;j<n;j++) s[j]=1/s[j];
        for(int p=1;p<=n;p++) { float t=0; for(int j=0;j<n;j++) { q[p][j]*=s[j]; t+=q[p][j]; } t=1/t; for(int j=0;j<n;j++) q[p][j]*=t; }
    }
    static float U[M],V[M]; float x[M],y[M],qa[M],qb[M]; int A[M],C[M]; double err=0;
    for(int j=0;j<n;j++) { U[j]=1; H[n][j]=0; N[1][j]=0; }
    for(int p=1;p<n;p++) {
        int na=0,nb=0; for(int j=0;j<n;j++) { if(q[p][j]>1e-5f) A[na++]=j; if(q[p+1][j]>1e-5f) C[nb++]=j; }
        for(int a=0;a<na;a++) { const float* k=KK[A[a]]; for(int c=0;c<nb;c++) sub[a][c]=k[C[c]]; x[a]=U[A[a]]; qa[a]=q[p][A[a]]; }
        for(int c=0;c<nb;c++) qb[c]=q[p+1][C[c]];
        double e=0;
        for(int it=0;it<=its;it++) {
            memset(y,0,sizeof(float)*nb);
            for(int a=0;a<na;a++) { const float f=x[a],*k=sub[a]; for(int c=0;c<nb;c++) y[c]+=f*k[c]; }
            for(int c=0;c<nb;c++) y[c]=y[c]>0?qb[c]/y[c]:0;
            float mx=0; e=0;
            for(int a=0;a<na;a++) { const float* k=sub[a]; __m128 s=_mm_setzero_ps(); int c=0; for(;c+4<=nb;c+=4) s=_mm_add_ps(s,_mm_mul_ps(_mm_loadu_ps(k+c),_mm_loadu_ps(y+c)));
                float t[4]; _mm_storeu_ps(t,s); float g=t[0]+t[1]+t[2]+t[3]; for(;c<nb;c++) g+=k[c]*y[c];
                float nx=g>0?qa[a]/g:0; e+=fabs(x[a]*g-qa[a]); x[a]=nx; mx=max(mx,nx); }
            const float g=1/mx; for(int a=0;a<na;a++) x[a]*=g; // a common factor is free
            if(e<0.003&&it) break;
        }
        err+=e;
        memset(y,0,sizeof(float)*nb); // last column step, then soft completion values of every job
        for(int a=0;a<na;a++) { const float f=x[a],*k=sub[a]; for(int c=0;c<nb;c++) y[c]+=f*k[c]; }
        for(int c=0;c<nb;c++) y[c]=y[c]>0?qb[c]/y[c]:0;
        for(int a=0;a<na;a++) { float* f=F[A[a]]; const float* k=sub[a]; for(int c=0;c<nb;c++) f[C[c]]+=x[a]*k[c]*y[c]; }
        for(int a=0;a<na;a++) { N[p][A[a]]+=log(x[a])-log(qa[a]); U[A[a]]=x[a]; }
        for(int j=0;j<n;j++) N[p+1][j]=0;
        for(int c=0;c<nb;c++) N[p+1][C[c]]=log(max(y[c],1e-30f));
        for(int i=0;i<n;i++) { float g=0; const float* k=KK[i]; for(int c=0;c<nb;c++) g+=k[C[c]]*y[c]; H[p][i]=g>0?float(tau*log(g)):-1; }
    }
    for(int j=0;j<n;j++) if(q[n][j]>1e-5f) N[n][j]-=log(q[n][j]);
    // mean field of the token cost and the price of a job that is still open after layer p
    static float mm[M+2][M]; for(int j=0;j<n;j++) mm[n+1][j]=0;
    for(int p=n;p>=1;p--) for(int j=0;j<n;j++) mm[p][j]=mm[p+1][j]+q[p][j];
    for(int p=0;p<=n;p++) { double T=L0,R=0; for(int j=0;j<n;j++) { T+=o[j]*(1-mm[p+1][j]); R+=pr[j]*mm[p+1][j]; } Tb[p]=T; PRb[p]=R; }
    static double ref[M],acc[M]; const double it=invB/tau;
    for(int j=0;j<n;j++) ref[j]=acc[j]=0;
    for(int p=1;p<=n;p++) { // N := (-cost - field) / tau; the free constant of the layer is set by mean(field / tau - log q) = 0
        double g=0; for(int j=0;j<n;j++) if(q[p][j]>1e-5f) g+=q[p][j]*(N[p][j]-log(q[p][j]));
        for(int j=0;j<n;j++) if(q[p][j]>1e-5f) { N[p][j]=float(-(pr[j]*Tb[p-1]+double(o[j])*PRb[p])*it-N[p][j]+g); ref[j]+=q[p][j]*N[p][j]; acc[j]+=q[p][j]; } }
    for(int j=0;j<n;j++) { ref[j]/=max(acc[j],1e-9); acc[j]=0; }
    for(int p=n;p>=1;p--) for(int j=0;j<n;j++) {
        mo[p][j]=mm[p+1][j]; const double m=min(1-1e-4,max(1e-4,double(mm[p+1][j])));
        D[p][j]=float(tau*(log(1-m)-HU*log(max(acc[j],1e-4))-ref[j]));
        if(q[p][j]>1e-5f) acc[j]+=q[p][j]*exp(min(50.0,N[p][j]-ref[j]));
    }
    q0=0; // rank += x'Ax/2 - x'Am for the open jobs x with mean m
    for(int i=0;i<n;i++) { pn[i]=0; for(int j=0;j<n;j++) { const float f=F[i][j]+F[j][i]; if(f>QT&&pn[i]<NB) { pj[i][pn[i]]=j; q0+=(pw[i][pn[i]++]=float(f*tau*QC))/2; } } }
    for(int p=1;p<=n;p++) for(int i=0;i<n;i++) for(int k=0;k<pn[i];k++) D[p][i]+=pw[i][k]*mm[p+1][pj[i][k]];
    return err/n;
}
// Move the prices of the jobs towards a beam population that visits them as early as the samples do.
void match(double eta) {
    auto L=[](double a) { a=min(.95,max(.05,a)); return log(a/(1-a)); };
    for(int p=1;p<n;p++) for(int j=0;j<n;j++) D[p][j]+=float(eta*tau*(L(vb[p][j])-L(mo[p][j])));
}
// Jobs that may follow job l in this layer, best first in NL levels of the gap to the threshold: value, O, job; Lc[l][v]: entries of level v and above.
constexpr int NL=64; alignas(16) float La[M][M+4],Lf[M][M+4]; alignas(16) int Lj[M][M+4]; short Lc[M][NL+1]; int Ls[M]; alignas(16) unsigned char pack[16][32]; u64 sp[256];
struct Stat { long states,gen,dup; int width; } stat;
// Beam of the given width; with until>0 the width follows the clock. dw>0: only positions within dw of the route in best.
bool run(double until,int width,Order& best,int dw=0) {
    static vector<State> cur,nxt; static vector<Cand> buf; static vector<Node> nd; static vector<int> tab,mk; for(int m=0;m<16;m++) { int c=0; for(int z=0;z<4;z++) if(m>>z&1) for(int k=0;k<4;k++) pack[m][c++]=(unsigned char)(z*4+k); pack[m][16]=(unsigned char)(c/4); }
    for(int m=0;m<256;m++) for(int k=0;k<8;k++) if(m>>k&1) sp[m]|=1ull<<8*k;
    static vector<float> sc; static vector<double> bs,sq; double dq=1.5; static int hist[4096];
    constexpr size_t NC=4000000; nd.clear(); cur.clear(); stat={};
    for(int i=0;i<n;i++) { lo3[i]=lo2[i]; hi3[i]=hi2[i]; }
    if(dw) for(int k=1;k<=n;k++) { int i=rankOf[best[k]]; lo3[i]=max(lo3[i],k-dw); hi3[i]=min(hi3[i],k+dw); }
    memset(winM,0,sizeof winM); memset(hiM,0,sizeof hiM);
    for(int j=0;j<n;j++) { for(int t=lo3[j];t<=hi3[j];t++) winM[t][j>>6]|=1ull<<(j&63); for(int t=hi3[j];t<=n;t++) hiM[t][j>>6]|=1ull<<(j&63); byD[j]=j; }
    sort(byD,byD+n,[](int a,int b){ return hi3[a]<hi3[b]; });
    State s0{}; s0.last=n; s0.v=q0; s0.node=-1; s0.T=L0; for(int i=0;i<n;i++) { s0.PR+=pr[i]; w[n][i]=0; }
    cur.push_back(s0);
    int Wt=width; double span=0.2*100*unitF/1000,tl=elapsed(); static double rate=0; const int nb=(n+7)/8; if(until>0) Wt=min(width,rate>0?int(max(30.0,(until-elapsed())/n/rate*(1+BSL))):1000);
    for(int t=0;t<n;t++) {
        const int pos=t+1,cap=6*Wt+M; const long st0=stat.states; int hb=1; while(3*hb<4*(cap+M)) hb*=2;
        for(int j=0;j<n;j++) X[j]=float(H[pos][j]+D[pos][j]-pr[j]*(Tb[pos]-o[j])*invB);
        int un[64],nu=0; alignas(16) u64 all[8],any[8]; { u64 *x=all,*y=any; memcpy(x,cur[0].b,64); memcpy(y,x,64); for(auto& s:cur) for(int k=0;k<8;k++) x[k]&=s.b[k],y[k]|=s.b[k]; for(int k=0;k<nb;k++) if((x[k>>3]^y[k>>3])>>(k&7)*8&255) un[nu++]=k; } // bytes on which the states differ
        for(int k=0;k<nu;k++) for(int m=1;m<256;m++) { const int by=un[k],j=by*8+__builtin_ctz(m); dt[by][m]=dt[by][m&(m-1)]+(j<n?D[pos][j]:0); }
        auto in=[](const u64* b,int j) { return b[j>>6]>>(j&63)&1; };
        if(t) { // share of the states in which a job is open
            u64 q[64]={}; int c=0; for(size_t k=0;k<cur.size();k+=1+cur.size()/100) { c++; for(int i=0;i<nu;i++) q[un[i]]+=sp[((unsigned char*)cur[k].b)[un[i]]]; }
            for(int j=0;j<n;j++) vb[t][j]=in(all,j)?0:in(any,j)?float(c-((unsigned char*)q)[j])/c:1;
        }
        for(int j=0;j<n;j++) for(int k=0;k<pn[j];k++) X[j]-=pw[j][k]*(t?vb[t][pj[j][k]]:1); // pair term of the new job, mean over the states
        auto baseOf=[&](const State& s) { float d=0; const unsigned char* b=(const unsigned char*)s.b; for(int k=0;k<nu;k++) d+=dt[un[k]][b[un[k]]]; return s.v+d-s.PR*(s.T-Tb[pos])*invB; };
        const int nt=nu?(un[nu-1]-un[0])/16+1:1,o0=nu?min(un[0],64-16*nt):0;
        auto free=[&](const u64* b,int j) { // all predecessors served; only bytes where states differ
            int r=1; for(int z=o0;z<o0+16*nt;z+=16) r&=_mm_testc_si128(_mm_loadu_si128((const __m128i*)((const char*)b+z)),_mm_loadu_si128((const __m128i*)((const char*)preM[j]+z))); return r;
        };
        bs.clear(); double bx=-1e300,ref=-1e30; int pm=1<<30; for(auto& s:cur) { bs.push_back(baseOf(s)); bx=max(bx,bs.back()); pm=min(pm,s.PR); }
        int cs[M],ncs=0; u64 cb[8]={}; for(int j=0;j<n;j++) if(in(winM[pos],j)&&!in(all,j)) { u64 m=0; for(int d=0;d<nw;d++) m|=preM[j][d]&~any[d]; if(!m) cs[ncs++]=j,cb[j>>6]|=1ull<<(j&63); }
        int sm[M],z0=n,c0=0,ca=0; for(int j=0;j<n;j++) ca+=in(any,j); for(int z=0;z<n;z++) { const int x=byD[z]; ca-=in(any,x); sm[z]=1<<30; if(in(all,x)) continue; z0=min(z0,z); if(hi3[x]<n) sm[z]=hi3[x]-pos-min(c0++,z-t+ca); }
        sm[n]=1<<30; for(int z=n;z>0;z--) sm[z-1]=min(sm[z-1],sm[z]); // least slack from job z of the deadline order on, over all states
        const int step=max(1,int(cur.size())/64),ch=ncs?cs[ncs-1]:-1; sq.clear();
        for(size_t k=0;k<cur.size();k+=step) { State& s=cur[k]; const __m128 b=_mm_set1_ps(float(bs[k])),p=_mm_set1_ps(float(s.PR));
            for(int x=ncs?cs[0]&~3:0;x<=ch;x+=4) {
                const __m128 e=_mm_sub_ps(_mm_add_ps(_mm_add_ps(_mm_load_ps(w[s.last]+x),_mm_load_ps(X+x)),b),_mm_mul_ps(p,_mm_load_ps(fO+x)));
                for(int m=_mm_movemask_ps(_mm_cmpgt_ps(e,_mm_set1_ps(float(ref-.9*span)-1e-6f)))&int((cb[x>>6]&~s.b[x>>6])>>(x&63));m;m&=m-1) { const int j=x+__builtin_ctz(m);
                    if(free(s.b,j)) { const double r=bs[k]+w[s.last][j]+X[j]-s.PR*double(fO[j]); ref=max(ref,r); sq.push_back(-r); } }
            } }
        float t1=-1e30f; { const size_t q=size_t(double(Wt)/step*dq*1.35); if(q<sq.size()) nth_element(sq.begin(),sq.begin()+q,sq.end()),t1=float(-sq[q]-ref); }
        bool open=int(cur.size())*20<Wt; float off,inc; int top,tr=0; auto bin=[&](float r) { return int(min(4096.f,max(0.f,(off-r)*inc))); };
        for(;;) { const long g0_=stat.gen,d0=stat.dup;
            off=float(.25*span); inc=float(4096/(1.5*span)); top=4096; int above=0; float th=open?-1e30f:off-4096/inc; if(!open) th=max(th,t1); const float g0=float(bx-ref)-th+1e-7f,gs=NL/float(1.5*span); memset(Ls,0,sizeof Ls);
            tab.assign(hb,-1); buf.clear(); memset(hist,0,sizeof hist);
            for(size_t k=0;k<cur.size()&&int(buf.size())<cap;k++) {
                State& s=cur[k]; if(k+4<cur.size()) __builtin_prefetch(&cur[k+4]);
                int lim=0;
                if(s.chk<=t) { // slack of the deadlines: the first saturated prefix must be served now
                    int c=0,m=1<<30; for(int z=z0;sm[z]<m;z++) { int x=byD[z]; if(in(s.b,x)) continue; int sl=hi3[x]-pos-c; if(sl<m) { m=sl; lim=hi3[x]; if(sl<=0) break; } c++; }
                    if(m<0) continue;
                    s.chk=t+m; if(m) lim=0;
                }
                stat.states++;
                const int l=s.last; short* cn=Lc[l];
                if(!Ls[l]) { // counting sort by level
                    Ls[l]=1; const float g1=g0+th-float(bx-ref); short v[M],jj[M]; float a[M]; int c=0; memset(cn,0,sizeof Lc[l]);
                    for(int x=ncs?cs[0]&~3:0;x<=ch;x+=4) if(const int h=cb[x>>6]>>(x&63)&15) {
                        const __m128 e=_mm_add_ps(_mm_load_ps(w[l]+x),_mm_load_ps(X+x)),g=_mm_add_ps(_mm_sub_ps(e,_mm_mul_ps(_mm_set1_ps(float(pm)),_mm_load_ps(fO+x))),_mm_set1_ps(g0));
                        if(int m=_mm_movemask_ps(_mm_cmpgt_ps(g,_mm_set1_ps(g1)))&h) { alignas(16) float ee[4],gg[4]; _mm_store_ps(ee,e); _mm_store_ps(gg,g);
                            for(;m;m&=m-1) { const int z=__builtin_ctz(m); a[c]=ee[z]; jj[c]=short(x+z); v[c]=short(min(NL-1.f,gg[z]*gs)); cn[v[c++]]++; } }
                    }
                    for(int i=NL-1;i>0;i--) cn[i-1]+=cn[i];
                    short at[NL]; for(int i=0;i<NL;i++) at[i]=cn[i+1];
                    for(int i=0;i<c;i++) { const int p=at[v[i]]++; La[l][p]=a[i]; Lf[l][p]=fO[jj[i]]; Lj[l][p]=jj[i]; }
                    for(int i=0;i<4;i++) La[l][c+i]=-2e30f;
                }
                const float bf=float(bs[k]-ref); const __m128 bb=_mm_set1_ps(bf),tt=_mm_set1_ps(th),pp=_mm_set1_ps(-float(s.PR));
                float cr[M+4]; int cj[M+4],nc=0; const int end=cn[int(min(NL-1.f,max(0.f,(g0+th-bf-1e-7f)*gs)))];
                const u64* hl=hiM[lim?lim:n]; int np=0;
                for(int g=0;g<end;g+=4) {
                    const __m128 r=_mm_add_ps(_mm_load_ps(La[l]+g),_mm_add_ps(bb,_mm_mul_ps(pp,_mm_load_ps(Lf[l]+g))));
                    const int m=_mm_movemask_ps(_mm_cmpgt_ps(r,tt)); alignas(16) float e[4]; _mm_store_ps(e,r);
                    for(int z=0;z<4;z++) { const int j=Lj[l][g+z]; cj[np]=j; cr[np]=e[z]; np+=m>>z&int((~s.b[j>>6]&hl[j>>6])>>(j&63))&1; }
                }
                for(int i=0;i<np;i++) { const int j=cj[i]; cj[nc]=j; cr[nc]=cr[i]; nc+=free(s.b,j); }
                for(int z=0;z<nc;z++) {
                    const float r=cr[z]; const int j=cj[z]; const u64 key=(s.h^Z[j])+Z2[j]; size_t p=(key>>20)&(hb-1); stat.gen++;
                    while(tab[p]>=0&&buf[tab[p]].h!=key) p=(p+1)&(hb-1);
                    if(tab[p]>=0) { stat.dup++; Cand& e=buf[tab[p]]; if(r>e.r) { int a=bin(e.r),b=bin(r); if(a<top) hist[a]--,above--; if(b<top) hist[b]++,above++; e.r=r; e.par=int(k); } continue; }
                    tab[p]=int(buf.size()); buf.push_back({key,r,int(k),j}); int b=bin(r); if(b<top) hist[b]++,above++;
                }
                if(above>Wt+Wt/16) { while(top>1&&above-hist[top-1]>=Wt) above-=hist[--top]; th=max(th,off-top/inc); }
            }
            dq=double(stat.gen-g0_)/max(1l,stat.gen-g0_-stat.dup+d0);
            if(!open&&t1>-1e29f&&int(buf.size())<=Wt) { t1=-1e30f; stat.states=st0;  continue; }
            if(open||int(buf.size())>=Wt*3/4) break;
            if(!tr++) span*=5; else open=true;
        }
        float thr=-1e30f;
        if(int(buf.size())>Wt) { 
            int z=0,a=0; while(z<top&&a+hist[z]<=Wt) a+=hist[z++]; // the bin of the last survivor
            if(z==top) a=0;
            sc.clear(); for(auto& c:buf) if(z==top||bin(c.r)==z) sc.push_back(-c.r);
            nth_element(sc.begin(),sc.begin()+Wt-a,sc.end()); thr=-sc[Wt-a]; span=.7*span+.3*1.6*max(double(-thr),2*unitF/1000); }
        if(nd.size()+buf.size()>NC) { // drop dead branches of the tree
            mk.assign(nd.size(),0); for(auto& s:cur) for(int k=s.node;k>=0&&!mk[k];k=nd[k].par) mk[k]=1;
            int m=0; for(size_t k=0;k<nd.size();k++) if(mk[k]) { nd[m]={nd[k].par<0?-1:mk[nd[k].par],nd[k].job}; mk[k]=m++; }
            nd.resize(m); for(auto& s:cur) if(s.node>=0) s.node=mk[s.node];
        }
        nxt.clear(); static float ul[M],uw[M][NB]; static int uj[M][NB]; int uc[M]; memset(uc,-1,sizeof uc);
        for(auto& c:buf) if(c.r>thr) {
            nxt.push_back(cur[c.par]); State& s=nxt.back(); const int j=c.job;
            if(uc[j]<0) { uc[j]=0; ul[j]=0; for(int k=0;k<pn[j];k++) { const int x=pj[j][k]; if(!in(any,x)) ul[j]+=pw[j][k]; else if(!in(all,x)) uj[j][uc[j]]=x,uw[j][uc[j]++]=pw[j][k]; } } // partners open in all states, in some
            float g=ul[j]; for(int k=0;k<uc[j];k++) { const int x=uj[j][k]; g+=uw[j][k]*float(int(~s.b[x>>6]>>(x&63)&1)); }
            s.b[j>>6]|=1ull<<(j&63); s.v-=g; s.v+=w[s.last][j]-double(pr[j])*s.T*invB; s.T+=o[j]; s.PR-=pr[j]; s.h^=Z[j]; s.last=j; nd.push_back({s.node,j}); s.node=int(nd.size())-1;
        }
        const size_t done=cur.size(); cur.swap(nxt); if(cur.empty()) return false;
        if(until>0) { double e=elapsed(); if(done>200&&e>tl) { double r=(e-tl)/done; rate=rate>0?.8*rate+.2*r:r; } tl=e; if(rate>0&&t+1<n) Wt=int(max(30.0,min({(until-e)/(n-1-t)/rate*(1+BSL*(1-2.0*(t+1)/n))/(1-BSL*t/n),Wt*1.3,double(width)}))); }
    }
    stat.width=int(stat.states/n); bool ok=false; Value v; double top=-1e300;
    if(check(best,v)) top=objective(v.g,v.r,v.c);
    for(auto& s:cur) { Order a{}; int p=n; for(int k=s.node;k>=0;k=nd[k].par) a[p--]=id[nd[k].job]; if(check(a,v)) { double f=objective(v.g,v.r,v.c); if(f>top) { top=f; best=a; ok=true; } } }
    return ok;
}
// Passes of equal time, each with prices corrected by the population of the one before. best: start value (may be empty) and result.
bool search(double until,int passes,Order& best,double eta=0.2) {
    bool ok=false;
    for(int k=0;k<passes;k++) {
        const double t=elapsed(); if(until-t<0.02) break;
        ok|=run(t+(until-t)/(passes-k),60000,best,k==passes-1?int(BDW):0); match(BET);
    }
    return ok;
}
}

KNOB(BMN,60)     // smallest input for the beam (0: never)
KNOB(BC,2.7)     // length of the cooling schedule that is cut off at the sampling temperature, judge seconds
KNOB(BK,10)      // chunk after which the samples are taken
KNOB(BD_,1.6)    // sampling time
KNOB(BNS,100)    // samples
KNOB(BTF,1)      // temperature of the model in units of the sampling temperature
KNOB(BSM,6)      // smoothing of the marginals in positions
KNOB(BFIN,0.35)  // final cold anneal
KNOB(BBS,1)      // share of the cost bias kept while sampling
KNOB(BMG,20)     // smallest mean gain (0 to 100) for the beam: sparse matrices stay with the anneal
KNOB(BPS,4)      // beams per side, prices of the open jobs corrected in between
int sampleAt=-1; double sampleT=0,meanGain=0;
const double unitSec=END_TIME/4.75; // judge second
// One cooling run. The share of applied draws falls geometrically from A0 to A1.
void coolByShare(Route& z,double T,double tmin,double until) {
    double start=elapsed(),span=until-start; const double T0=T;
    const int chunks=int(CHN); curveN=0;
    biasB=n>=CBN?BS*invB:0;
    core.soft=double(z.v.c)>SOFT*double(B); core.OVER=OV; core.OGAIN=OG; core.floorB=biasB;
    if(core.soft && double(pool.minCost)>0.999*double(B)) biasB=BB*invB;
    double deep=1;
    for(int c=0;c<chunks;c++) {
        if(elapsed()>=until-0.001) break;
        if(!core.soft && biasB>0 && c>=BQ*chunks) biasB=BS*invB*(1-(c-BQ*chunks+1)/(chunks-BQ*chunks));
        core.defects=FN>0; core.floorR=FN; core.floorK=deep*pow(FR,max(0.0,c-FE*chunks));
        segment(z,T,T,start+span*(c+1)/chunks);
        if(core.defects && c<FE*chunks) {
            const double f=log((1.0+core.countDefects())/(1+DN*n*exp(-DG*c/(FE*chunks))));
            deep=max(0.2,min(8.0,deep*exp(max(-0.22,min(0.22,DH*f)))));
        }
        double a=(core.nApplied+0.5)/(core.nDrawn+1.0),goal=A0*pow(A1/A0,double(c+1)/(chunks-1));
        curve[curveN++]=Curve{T,a};
        if(c==sampleAt) { // hold this temperature and hand routes to the beam
            sampleT=T; biasB*=BBS; const double from=elapsed();
            for(int q=1;q<=BNS;q++) { segment(z,T,T,from+BD_*unitSec*q/BNS); bm::add(z.a); }
            break;
        }
        T=max(tmin,T*max(0.8,min(1.0,exp((log(goal)-log(a))/SLP))));
        if(core.soft) T=max(tmin,min(T,T0*exp(-GS*double(c+1)/(chunks-1)))); // a tight budget blocks moves at any T
    }
    biasB=0; core.soft=core.defects=false;
}
void reheats(Route& z,double t0,double t1,double until) {
    int off=0,tries=0,wins=0; (void)tries; (void)wins;
    while(elapsed()<until-0.003) {
        int width=min(n,int(W0+unit()*(W1-W0+1)));
        off+=int(width*0.618)+rnd(max(1,width/4)); if(off>=n) off-=n;
        int lb=max(0,min(n-width,off-width/2));
        double before=pool.score;
        z.load(pool.best);
        segment(z,t0,t1,min(until,elapsed()+TD*0.001*width/60),lb,lb+width);
        ++tries; wins+=pool.score>before;
    }
}
void optimize() {
    for(int j=0;j<16384;j++) noiseTable[j]=-log((j+0.5)/16384.0);
    core.init();
    Route z;
    // Reduce cost a little further when the first feasible route has
    // almost no room to trade tokens for good arcs.
    if(pool.minCost>B-B/400 && pool.minCost>lowerBound && elapsed()+0.2<END_TIME) {
        double stop=elapsed()+0.20*(END_TIME-elapsed());
        for(int r=0;r<6 && elapsed()<stop;r++) {
            z.load(pool.cheap);
            double temp=(r%2==0 ? 0.006 : 0.025)/n;
            anneal(z,true,temp,0.00008/n,min(stop,elapsed()+0.115),false);
            Order guide=z.pos;
            z.load(pool.cheap);
            windowDP(z,7,min(stop,elapsed()+0.018),&guide);
            groupPass(z,r&1,stop);
            if(pool.minCost<B-B/300) break;
        }
    }
    z.load(pool.best);
    descent(z,false,5,min(END_TIME,elapsed()+0.11));
    pool.offer(z.a);
    if(elapsed()>=END_TIME-0.01) return;
    z.load(pool.best);
    double sd=lists(z);
    double scale=max(sd,0.015/n);
    double remain=END_TIME-elapsed();
    if(remain>0.18) {
        double cap=elapsed()+min(0.092,0.060*remain);
        probe.run(z,scale,cap);
        cover(min(END_TIME,elapsed()+min(0.066,0.042*remain)));
        if(pool.score>objective(z.v.g,z.v.r,z.v.c)+1e-10) {
            z.load(pool.best);
            scale=max(lists(z),0.015/n);
        }
    }
    if(freeJobs==n && n>=100 && lowerBound==pool.minCost) scale*=0.55;
    scale=max(scale*calibration(scale),0.015/n);
    // Start the next cooling run from a fully validated incumbent.
    double begin=elapsed(),budget=END_TIME-begin;
    if(budget<=0) return;
    const double stop[]={0.36,0.60,0.79,0.90};
    const double hot[]={0.59,0.34,0.245,0.18};
    if(SCH>0 && n>=60 && (SCH>1 || double(pool.minCost)<=(SOFT<1?0.9998:0.999)*double(B))) {
        for(int i=1;i<=n;i++) for(int j=1;j<=n;j++) meanGain+=edge[i][j].g/(1000.0*n*(n-1));
        if(BMN>0 && n>=BMN && meanGain>BMG && double(pool.minCost)<0.999*double(B)) {
            bm::clear(); bm::init(); sampleAt=int(BK); z.load(pool.best); double p0=pool.score;
            coolByShare(z,1.4*scale*HS,1.4*scale*0.015,begin+BC*unitSec*F0); sampleAt=-1;
            const double fin=END_TIME-BFIN*unitSec; double t1=elapsed(),t2=t1,err=0,p1=pool.score; bool ok=false; int wide=0; p0=-1e9;
            err=bm::fit(sampleT*BTF,30,int(BSM)); t2=elapsed();
            Order a=pool.best;
            if(bm::search(fin,int(BPS),a)) { ok=true; Value v; check(a,v); p0=objective(v.g,v.r,v.c); pool.offer(a); }
            wide=bm::stat.width;
            const double t3=elapsed(),keep=A0; double p3=pool.score; A0=0.005; z.load(pool.best); coolByShare(z,1.4*scale*0.12,1.4*scale*0.015,END_TIME-0.03); A0=keep;
            (void)t1; (void)err; (void)t3; (void)p1; (void)p3; (void)wide; (void)p0;
            z.load(pool.best); descent(z,false,8,END_TIME); pool.offer(z.a);
            return;
        }
        const int runs=n<=int(RN)?2:1; const double part=budget/runs; double p0=pool.score,p1=0,th=0,te=0; (void)p0;
        for(int k=0;k<runs;k++) {
            const double from=begin+part*k;
            z.load(pool.best);
            coolByShare(z,1.4*scale*HS,1.4*scale*0.015,from+part*F0);
            th=tempAt(AH),te=tempAt(AE),p1=pool.score; (void)p1;
            reheats(z,th,te,from+part*(k+1<runs?0.995:SU));
        }
        z.load(pool.best); descent(z,false,8,END_TIME); pool.offer(z.a);
        return;
    }
    for(int r=0;r<4;r++) {
        // Keep the last fraction for a final descent.
        double until=begin+budget*stop[r]*(0.985/0.90);
        if(elapsed()>=until) continue;
        z.load(pool.best);
        if(double(z.v.c)>0.999*double(B) && r!=3) binding(z,scale*hot[r]*0.7,scale*0.06,until);
        else if(r>=2 && n>=150) tiles(z,scale,r,until);
        else {
            biasB=(n>=CBN && r<CBPH)?CB*invB:0;
            improve(z,scale*hot[r],scale*(r==3?0.025:0.095),until);
            biasB=0;
        }
    }
    z.load(pool.best);
    descent(z,false,8,END_TIME);
    pool.offer(z.a);
}
void solve() {
    prepare();
    for(int x=1;x<=n;x++) if(lo[x]<hi[x]) mobile.push_back(x);
    Order a{};
    // O(n^2+M) initial construction. Never commit a partial schedule.
    if(construct(a,0,0,1e30)) pool.offer(a);
    if(freeJobs<2) return;
    if(n<=9) {
        int d[K]={};
        for(int x=1;x<=n;x++) d[x]=degree[0][x];
        tiny(1,a,d,L0,0);
        return;
    }
    for(int j=1;j<6 && elapsed()<END_TIME;j++) {
        if(construct(a,j&1,j/2,END_TIME)) pool.offer(a);
    }
    if(!pool.have && pool.minCost<INF) recover();
    if(pool.have && (Q>0 || anyGain) && elapsed()<END_TIME) optimize();
}
// Settings per kind of input: share of zero gains, precedences per job, mean window.
void tune() {
    if(n<100) return;
    double zero=0,wide=0,dense=0;
    for(int i=1;i<=n;i++) { dense+=double(suc[i].size())/n; wide+=double(origH[i]-origL[i]+1)/n/n; for(int j=1;j<=n;j++) zero+=i!=j && edge[i][j].g==0; }
    zero/=double(n)*(n-1);
    (void)wide;
    if(zero>0.5) { }
    else if(dense>4) { }
}
int main() {
    started=Clock::now();
    readData();
    tune();
    solve();
    const Order* ans=pool.answer();
    // No unchecked fallback. Lack of a budget witness is a failed test.
    if(!ans) return 1;
    for(int i=1;i<=n;i++) printf("%d%c",(*ans)[i],i==n?'\n':' ');
    return 0;
}
