// zonelamps.h - zone lamps from the XI Model Viewer / xi-tools data (ffxi_zonelights.txt, xiviewer_zonelights_pack.py),
// shared by the DXVK chain (d3d9bias) and the Remix shim. Header only; include once per DLL.
//
// FFXI draws its street lamps, lanterns and torches as glow sprites ("Light" effect generators) and lights meshes only
// with the zone's point lights, so a lamp without a point light next to it lights nothing; home points, survival
// guides and waypoints light nothing at all. This adds them as point lamps:
//   * the zone: the game opens the zone's DAT at zone-in (FFXiMain's CreateFileA, hooked through its import table);
//     if that hook can't be placed, the zone whose point lights match the game's own lamps is used;
//   * day / night: FFXI scales its lamps over the day. The game's lamps are matched to the zone's point lights and
//     the median of (game colour / table colour) / 3 (3 = the ratio at full strength, measured in game) scales the
//     fixtures the same way. Home points & co. stay lit;
//   * zlPick(): lamps nearest the camera, colour in the game's lamp units (colour / distance^2, cut off at range).
// Host: zlLoad(path) once, zlHookFiles() once FFXiMain is loaded, zlGameLamp() for each game point lamp seen, zlPick()
// once per frame. ZL_LOG(fmt, ...) must be defined before including.
#pragma once
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>

// p: FFXI world position, c: table colour, r: reach (the lamp lights nothing past it).
struct ZlLamp { float p[3]; float c[3]; float r; int kind; };  // kind: -3 dark lamp, -2 point, -1 fixture, 0 home point, 1 guide, 2 waypoint
struct ZlZone { std::string dat, name; int id; std::vector<ZlLamp> points, fixtures, npcs, dark; std::unordered_map<long long, std::vector<int>> grid;
    std::vector<std::string> subDats; std::vector<int> subs, parents; };  // sub-areas: shops / houses swapped in without a zone change

// One zone per DAT. grid: point lights by 1x1 cell (x, z) for the game-lamp matching below.
static std::vector<ZlZone> g_zl;
static std::unordered_map<std::string, int> g_zlByDat;  // "ROM/1/35.DAT" style key (upper case, '/') -> zone
static std::unordered_map<long long, std::vector<int>> g_zlAllGrid;  // point light cell -> zones (fallback zone vote)
static volatile LONG g_zlZone = -1, g_zlFileZone = -1;  // current zone; last zone DAT the game opened (any thread)
static bool g_zlHooked;
// day / night: g_zlFactor (1 = full strength) follows this frame's game / table colour ratios in g_zlRatios
static float g_zlFactor = 1.0f; static DWORD g_zlFactorTick; static std::vector<float> g_zlRatios;
static unsigned g_zlMatch, g_zlMiss; static std::unordered_map<int, unsigned> g_zlVotes;  // zone -> game lamps matching it

// Grid key of the 1x1 cell holding (x, z).
static long long zlCell(float x, float z) { return ((long long)(int)floorf(x) << 32) ^ (unsigned)(int)floorf(z); }

// Reads the lamp table. Lines: "Z <dat> <id> <name>" starts a zone, "S <dat>" names a sub-area DAT of it,
// "P|H|N|L x y z r g b reach [kind]" adds a point light, a lamp fixture, a home point / guide / waypoint, or the light of a
// lamp the game leaves dark while other copies of the same lamp are lit (remixshim\darklamps.py).
// False if the file is missing or holds no zones.
static bool zlLoad(const char* path) {
    FILE* f = _fsopen(path, "r", _SH_DENYNO);
    if (!f) { ZL_LOG("zone lamps: no %s", path); return false; }
    char line[512]; int cur = -1; unsigned np = 0, nh = 0, nn = 0, nl = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == 'Z' && line[1] == ' ') {
            char dat[64] = ""; int id = -1, off = 0;
            if (sscanf_s(line + 2, "%63s %d %n", dat, (unsigned)sizeof dat, &id, &off) < 2) continue;
            for (char* c = dat; *c; c++) { if (*c == '\\') *c = '/'; *c = (char)toupper((unsigned char)*c); }
            auto it = g_zlByDat.find(dat);
            if (it != g_zlByDat.end()) { cur = it->second; continue; }  // a DAT shared by two zone ids: one zone
            ZlZone z; z.dat = dat; z.id = id; z.name = line + 2 + off; while (!z.name.empty() && (z.name.back() == '\n' || z.name.back() == '\r')) z.name.pop_back();
            g_zl.push_back(z); cur = (int)g_zl.size() - 1; g_zlByDat[dat] = cur;
            continue;
        }
        if (cur < 0 || line[1] != ' ') continue;
        if (line[0] == 'S') { char sd[64] = ""; if (sscanf_s(line + 2, "%63s", sd, (unsigned)sizeof sd) == 1) g_zl[cur].subDats.push_back(sd); continue; }
        ZlLamp l = {}; int kind = 0;
        int got = sscanf_s(line + 2, "%f %f %f %f %f %f %f %d", &l.p[0], &l.p[1], &l.p[2], &l.c[0], &l.c[1], &l.c[2], &l.r, &kind);
        if (got < 7 || l.r <= 0) continue;
        ZlZone& z = g_zl[cur];
        if (line[0] == 'P') {
            l.kind = -2; z.grid[zlCell(l.p[0], l.p[2])].push_back((int)z.points.size()); z.points.push_back(l); np++;
            auto& v = g_zlAllGrid[zlCell(l.p[0], l.p[2])]; if (v.empty() || v.back() != cur) v.push_back(cur);
        } else if (line[0] == 'H') { l.kind = -1; z.fixtures.push_back(l); nh++; }
        else if (line[0] == 'L') { l.kind = -3; z.dark.push_back(l); nl++; }
        else if (line[0] == 'N') { l.kind = got >= 8 ? kind : 0; z.npcs.push_back(l); nn++; }
    }
    fclose(f);
    // sub-area links both ways, once every zone is known (a sub-area can be listed before its own Z line)
    unsigned ns = 0;
    for (size_t z = 0; z < g_zl.size(); z++)
        for (auto& sd : g_zl[z].subDats) { auto it = g_zlByDat.find(sd); if (it == g_zlByDat.end() || it->second == (int)z) continue;
            g_zl[z].subs.push_back(it->second); g_zl[it->second].parents.push_back((int)z); ns++; }
    ZL_LOG("zone lamps: %u sub-areas with lamps of their own", ns);
    ZL_LOG("zone lamps: %u zones, %u point lights, %u lamp fixtures, %u home points / guides / waypoints, %u dark lamps (%s)",
        (unsigned)g_zl.size(), np, nh, nn, nl, path);
    return !g_zl.empty();
}

// a sub-area counts as the zone it belongs to (the current zone if that is one of its parents)
static int zlGroup(int z) {
    const auto& ps = g_zl[z].parents;
    if (ps.empty()) return z;
    for (int p : ps) if (p == g_zlZone) return p;
    return ps[0];
}
// Switches the current zone; the day / night factor and the vote counts start over.
static void zlSetZone(int z, const char* why) {
    if (z == g_zlZone) return;
    InterlockedExchange(&g_zlZone, z); g_zlFactor = 1.0f; g_zlFactorTick = 0; g_zlMatch = g_zlMiss = 0; g_zlVotes.clear();
    if (z >= 0) ZL_LOG("zone lamps: zone %s %d %s (%s): %u fixtures, %u home points / guides / waypoints", g_zl[z].dat.c_str(), g_zl[z].id,
        g_zl[z].name.c_str(), why, (unsigned)g_zl[z].fixtures.size(), (unsigned)g_zl[z].npcs.size());
}

// "...\ROM3\5\7.DAT" (game folder or an XIPivot overlay) -> zone index, or -1
static int zlZoneOfPath(const char* path) {
    if (!path) return -1;
    const char* best = 0;  // the last "ROM..." path part, so an overlay folder in front of it doesn't matter
    for (const char* s = path; *s; s++)
        if ((s[0] == 'R' || s[0] == 'r') && (s[1] == 'O' || s[1] == 'o') && (s[2] == 'M' || s[2] == 'm') && (s == path || s[-1] == '\\' || s[-1] == '/')) best = s;
    if (!best) return -1;
    char key[64]; size_t n = 0;
    for (const char* s = best; *s && n < sizeof key - 1; s++) key[n++] = *s == '\\' ? '/' : (char)toupper((unsigned char)*s);
    key[n] = 0;
    auto it = g_zlByDat.find(key);
    return it == g_zlByDat.end() ? -1 : it->second;
}

typedef HANDLE(WINAPI* ZlCreateFileA_t)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static ZlCreateFileA_t o_zlCreateFileA;
// Runs on whatever thread the game loads files on, so it only notes the zone; zlPick decides on the render thread.
// The last few DATs the game opened (ROM-relative), for [Debug] BumpSource. A small ring written from the loader
// thread; a torn read only garbles a debug log line.
static char g_recentDat[8][48]; static volatile LONG g_recentDatN;
static void zlNoteDat(LPCSTR name) {
    if (!name) return;
    const char* best = 0;
    for (const char* s = name; *s; s++)
        if ((s[0] == 'R' || s[0] == 'r') && (s[1] == 'O' || s[1] == 'o') && (s[2] == 'M' || s[2] == 'm') && (s == name || s[-1] == '\\' || s[-1] == '/')) best = s;
    if (!best) return;
    LONG i = InterlockedIncrement(&g_recentDatN) - 1;
    strncpy_s(g_recentDat[i & 7], sizeof g_recentDat[0], best, _TRUNCATE);
}
static HANDLE WINAPI zl_CreateFileA(LPCSTR name, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD fl, HANDLE t) {
    zlNoteDat(name);
    int z = zlZoneOfPath(name);
    if (z >= 0) InterlockedExchange(&g_zlFileZone, z);  // picked up by zlPick on the render thread
    return o_zlCreateFileA(name, a, s, sa, c, fl, t);
}
// FFXiMain.dll's import of kernel32 CreateFileA -> zl_CreateFileA (the previous target, e.g. another hook, is chained)
static void zlHookFiles() {
    if (g_zlHooked || g_zl.empty()) return;
    HMODULE m = GetModuleHandleA("FFXiMain.dll");
    if (!m) return;  // not loaded yet: the host calls again later
    g_zlHooked = true;
    BYTE* b = (BYTE*)m; IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) { ZL_LOG("zone lamps: FFXiMain has no imports"); return; }
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(b + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp((char*)(b + d->Name), "KERNEL32.dll")) continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(b + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA* iat = (IMAGE_THUNK_DATA*)(b + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((char*)((IMAGE_IMPORT_BY_NAME*)(b + names->u1.AddressOfData))->Name, "CreateFileA")) continue;
            if (iat->u1.Function == (ULONG_PTR)zl_CreateFileA) return;  // ours already: hooking it again would make it call itself
            DWORD old; VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            o_zlCreateFileA = (ZlCreateFileA_t)iat->u1.Function; iat->u1.Function = (ULONG_PTR)zl_CreateFileA;
            VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
            ZL_LOG("zone lamps: watching FFXiMain's zone file opens");
            return;
        }
    }
    ZL_LOG("zone lamps: FFXiMain imports no CreateFileA; the zone comes from the game's lamps");
}

// A point lamp the game used this frame (FFXI world space, the game's colour units). unit: the game colour of a full-strength
// lamp per table colour: 3 for the game's shader lamps (c11-c18), 1 for fixed-function lights (Diffuse = the table colour,
// the 3 sits in Attenuation2 = 1/3); 0 = only use it to find the zone.
static void zlGameLamp(const double* p, const float* c, float unit = 3.0f) {
    float mc = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
    // every game lamp votes for the zones holding a point light there (FFXI also opens other zones' and rooms' DATs, so
    // a file open alone is not the zone: zlPick weighs it against these votes)
    for (int dx = -1; dx <= 1; dx++) for (int dz = -1; dz <= 1; dz++) {
        auto it = g_zlAllGrid.find(zlCell((float)p[0] + dx, (float)p[2] + dz));
        if (it == g_zlAllGrid.end()) continue;
        for (int zi : it->second) {
            auto g = g_zl[zi].grid.find(zlCell((float)p[0] + dx, (float)p[2] + dz));
            if (g == g_zl[zi].grid.end()) continue;
            for (int i : g->second) { const ZlLamp& l = g_zl[zi].points[i];
                if (fabs(l.p[0] - p[0]) < 0.3 && fabs(l.p[1] - p[1]) < 0.3 && fabs(l.p[2] - p[2]) < 0.3) { g_zlVotes[zlGroup(zi)]++; break; } }
        }
    }
    // then the current zone's own point light at this spot, for the day / night ratio
    int z = g_zlZone;
    if (z < 0) return;
    const ZlLamp* hit = 0;
    std::vector<int> grp(1, z); grp.insert(grp.end(), g_zl[z].subs.begin(), g_zl[z].subs.end());
    for (int gz : grp) { const ZlZone& Z = g_zl[gz];
    for (int dx = -1; dx <= 1 && !hit; dx++) for (int dz = -1; dz <= 1 && !hit; dz++) {
        auto it = Z.grid.find(zlCell((float)p[0] + dx, (float)p[2] + dz));
        if (it == Z.grid.end()) continue;
        for (int i : it->second) { const ZlLamp& l = Z.points[i];
            if (fabs(l.p[0] - p[0]) < 0.3 && fabs(l.p[1] - p[1]) < 0.3 && fabs(l.p[2] - p[2]) < 0.3) { hit = &l; break; } }
    } if (hit) break; }
    if (!hit) { g_zlMiss++; return; }
    g_zlMatch++;
    float mt = hit->c[0] > hit->c[1] ? (hit->c[0] > hit->c[2] ? hit->c[0] : hit->c[2]) : (hit->c[1] > hit->c[2] ? hit->c[1] : hit->c[2]);
    if (unit > 0 && mt > 0.01f && g_zlRatios.size() < 512) g_zlRatios.push_back(mc / mt / unit);
}

// Distance from p to the nearest lamp (point light or fixture) of the current zone and its shops / houses; 1e9 if none.
static float zlNearestLamp(const float* p) {
    int z = g_zlZone; if (z < 0) return 1e9f;
    float best = 1e18f;
    auto scan = [&](const std::vector<ZlLamp>& v) { for (const ZlLamp& l : v) {
        float dx = (float)l.p[0] - p[0], dy = (float)l.p[1] - p[1], dz = (float)l.p[2] - p[2], d = dx * dx + dy * dy + dz * dz;
        if (d < best) best = d; } };
    scan(g_zl[z].points); scan(g_zl[z].fixtures);
    for (int s : g_zl[z].subs) { scan(g_zl[s].points); scan(g_zl[s].fixtures); }
    return sqrtf(best);
}

// Once per frame, after the frame's zlGameLamp calls: up to maxN lamps within reach of the camera, nearest first.
// strength scales the fixtures (on top of the game's day / night factor), npcStrength home points & co, darkStrength the lamps the
// game leaves dark (1 = like their lit copies, day and night)
static void zlPick(const double* cam, std::vector<ZlLamp>& out, int maxN, float reach, float strength, float npcStrength, bool points, float darkStrength = 0) {
    out.clear();
    // every 30 frames: the zone the game's lamps vote for; a zone file opened since is taken only if the lamps give it at
    // least a quarter of the winner's votes, or when the game shows no lamps at all (a zone without point lights)
    static unsigned frames; static LONG lastFile = -1;
    if (++frames >= 30) {
        frames = 0;
        unsigned total = 0; int best = -1; unsigned bv = 0;
        for (auto& v : g_zlVotes) { total += v.second; if (v.second > bv) { bv = v.second; best = v.first; } }
        int file = g_zlFileZone >= 0 ? zlGroup(g_zlFileZone) : -1; unsigned fv = 0;  // a house / shop DAT opens its zone's group
        if (file >= 0) { auto f = g_zlVotes.find(file); if (f != g_zlVotes.end()) fv = f->second; }
        if (total < 20) { if (file >= 0 && file != lastFile && file != g_zlZone) zlSetZone(file, "zone file opened, no game lamps to check"); }
        else {
            // zones the lamps support (a quarter of the winner's votes or more); a DAT can exist twice (Bastok Markets:
            // ROM/1/35 named, ROM/1/105 unnamed, same lamps), so the one with more fixtures and home points wins
            auto lights = [](int z) { return g_zl[z].fixtures.size() + g_zl[z].npcs.size(); };
            int pick = -1;
            for (auto& v : g_zlVotes) if (v.second * 4 >= bv && (pick < 0 || lights(v.first) > lights(pick) ||
                (lights(v.first) == lights(pick) && (v.first == g_zlZone || (pick != g_zlZone && v.second > g_zlVotes[pick]))))) pick = v.first;
            int cur = g_zlZone; bool curOk = false;
            if (cur >= 0) { auto c = g_zlVotes.find(cur); curOk = c != g_zlVotes.end() && c->second * 4 >= bv; }
            if (curOk && pick >= 0 && lights(cur) >= lights(pick)) pick = cur;
            // the zone file the game opened wins whenever its lamps are supported too: present and past ([S]) versions of a
            // zone share lamp positions, and the fixture count alone picked Southern San d'Oria [S] over the present one
            static int opened = -1; if (file >= 0) opened = file;
            if (opened >= 0) { auto o = g_zlVotes.find(opened); if (o != g_zlVotes.end() && o->second * 4 >= bv) pick = opened; }
            if (pick >= 0 && pick != cur) zlSetZone(pick, pick == file ? "zone file opened, the game's lamps agree" : "matched the game's lamps");
        }
        if (file >= 0 && file != lastFile && file != g_zlZone) ZL_LOG("zone lamps: ignored opened file %s (game lamps: %u for it, %u for %s)",
            g_zl[file].dat.c_str(), fv, bv, best >= 0 ? g_zl[best].name.c_str() : "-");
        lastFile = file; g_zlVotes.clear();
    }
    DWORD now = GetTickCount();
    // day / night: the brightest of the game's lamps in view (90th percentile), not the median. The game dims or switches
    // off some lamps by itself (by distance / angle), and a median over whichever lamps are on screen fell to 0 when
    // looking at those, turning every zone lamp off. Rises quickly, falls slowly (~10 s), so the view cannot flick it.
    static float p10, p50, p90; static unsigned nr;
    if (!g_zlRatios.empty()) {
        std::sort(g_zlRatios.begin(), g_zlRatios.end());
        size_t n = g_zlRatios.size();
        float m = g_zlRatios[(n * 9) / 10 < n ? (n * 9) / 10 : n - 1]; if (m > 3.0f) m = 3.0f;
        p10 = g_zlRatios[n / 10]; p50 = g_zlRatios[n / 2]; p90 = m; nr = (unsigned)n;
        g_zlFactor += (m - g_zlFactor) * (m > g_zlFactor ? 0.1f : 0.002f); g_zlFactorTick = now; g_zlRatios.clear();
    }
    static DWORD rlogT;
    if (now - rlogT > 30000 && nr) { rlogT = now; ZL_LOG("zone lamps: game lamp brightness ratios p10 %.2f p50 %.2f p90 %.2f (%u) -> factor %.2f", p10, p50, p90, nr, g_zlFactor); }
    static DWORD logT;
    if (now - logT > 60000 && g_zlZone >= 0) { logT = now;
        ZL_LOG("zone lamps: %s, day/night factor %.2f, game lamps matched %u / missed %u", g_zl[g_zlZone].name.c_str(), g_zlFactor, g_zlMatch, g_zlMiss); g_zlMatch = g_zlMiss = 0; }
    // the lamps: every one in reach, scaled, sorted by distance
    int z = g_zlZone;
    if (z < 0 || maxN <= 0) return;
    const ZlZone& Z = g_zl[z];
    std::vector<std::pair<float, ZlLamp>> near_;
    auto consider = [&](const ZlLamp& l, float k) {
        float dx = (float)(l.p[0] - cam[0]), dy = (float)(l.p[1] - cam[1]), dz = (float)(l.p[2] - cam[2]);
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d > l.r + reach || k <= 0) return;
        ZlLamp o = l; for (int i = 0; i < 3; i++) o.c[i] = l.c[i] * k; near_.push_back({ d, o });
    };
    float fk = 3.0f * strength * g_zlFactor;
    std::vector<int> grp(1, z); grp.insert(grp.end(), Z.subs.begin(), Z.subs.end());  // the zone and its shops / houses
    for (int gz : grp) { const ZlZone& G = g_zl[gz];
        for (const ZlLamp& l : G.fixtures) consider(l, fk);
        for (const ZlLamp& l : G.dark) consider(l, 3.0f * darkStrength * g_zlFactor);
        for (const ZlLamp& l : G.npcs) if (l.kind == 0) consider(l, 3.0f * npcStrength);  // home point crystals only (not guides / waypoints)
        if (points) for (const ZlLamp& l : G.points) consider(l, 3.0f * g_zlFactor); }
    std::sort(near_.begin(), near_.end(), [](auto& a, auto& b) { return a.first < b.first; });
    // no pop-in: a lamp fades in over the outer 30% of its reach, and as it nears the edge of the maxN nearest (the
    // lamp ranked maxN+1 sets that edge) it fades out, so lamps trade places smoothly as the camera moves
    float cut = near_.size() > (size_t)maxN ? near_[maxN].first : 1e9f;
    for (size_t i = 0; i < near_.size() && (int)i < maxN; i++) {
        ZlLamp o = near_[i].second; float d = near_[i].first, full = o.r + reach;
        float k = (full - d) / (0.3f * full); k = k < 0 ? 0 : k > 1 ? 1 : k;
        if (cut < 1e8f) { float w = cut * 0.25f > 4.f ? cut * 0.25f : 4.f, kr = (cut - d) / w; k *= kr < 0 ? 0 : kr > 1 ? 1 : kr; }
        k = k * k * (3 - 2 * k);
        if (k <= 0.001f) continue;
        for (int c = 0; c < 3; c++) o.c[c] *= k;
        out.push_back(o);
    }
}
