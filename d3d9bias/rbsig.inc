// What the asynchronous readback needs from the draws: a signature of the last draw into a small render
// target (FFXI's visibility tests), plus the readback listing (d3d9_readbacks.txt) that groups those tests.

// Readback test signature (asynchronous readback, d3d8to9_surface.cpp): FFXI draws a test shape into a tiny
// render target, copies it and reads it back. The shape's position (first user-pointer vertex, or the world
// translation for buffer draws) and triangle count identify the test across frames, so a lock is answered
// with the same object's result from 2 frames earlier, not by the order the tests happen to run in.
static float g_testPos[3];
static unsigned g_testPrims, g_testHash;  // hash of the test's vertex data (FFXI's tests differ only in texture coordinates)
static float g_testData[32];               // the test's vertex data as floats (positions and texture coordinates)
static unsigned g_testCount;
static bool g_testValid, g_testUP;
static DWORD g_testTex;
static void testSignature(UINT prims, const void* v, UINT stride) {
    if (!g_rtW || g_rtW > 256) return;
    if (v && stride >= 12) memcpy(g_testPos, v, 12);
    else memcpy(g_testPos, g_worldT, 12);
    DWORD h = 2166136261u;
    if (v && stride) {
        UINT bytes = stride * (prims + 2);  // the vertices of a strip of prims triangles (at most a few)
        if (bytes > 512) bytes = 512;
        for (UINT i = 0; i < bytes; i++) h = (h ^ ((const BYTE*)v)[i]) * 16777619u;
    } else for (int i = 0; i < 3; i++) h = (h ^ *(const DWORD*)&g_worldT[i]) * 16777619u;
    g_testHash = h;
    if (v && stride) {
        UINT bytes = stride * (prims + 2);
        if (bytes > sizeof(g_testData)) bytes = sizeof(g_testData);
        memcpy(g_testData, v, bytes & ~3u); g_testCount = bytes / 4;
    } else { memcpy(g_testData, g_worldT, 12); g_testCount = 3; }
    g_testPrims = prims; g_testValid = true; g_testUP = v != 0;
    g_testTex = g_rbListUntil ? curTex() : 0;
    rbsNote(prims, v, stride);
}

// Readback listing (%LOCALAPPDATA%\FFXIChain\d3d9_readbacks_<character>.txt, or d3d9_readbacks.txt in the game
// folder): for 2 seconds every readback test is grouped by what was drawn for it (texture, triangles, user
// pointer or buffer), with tests per frame and how many different positions each group had.
struct RbGroup { unsigned tests; std::vector<std::array<float, 3>> positions; };
static std::set<unsigned> g_rbHashes;  // distinct vertex data over the listing
static std::map<std::string, RbGroup> g_rbList;
static unsigned g_rbListFrames;
static volatile float g_asyncTolerance = 0.02f;  // [Chain] AsyncReadbackTolerance
static volatile long g_asyncFollow = 1;  // [Chain] AsyncReadbackFollow (live): follow tests by their shared movement
static long g_asyncPredicted;  // locks followed by the shared movement of the tests (readback.inc)
static long g_asyncWrongFollow;  // late answers found wrong 2 frames later (those tests are then read directly for a while)
static long g_asyncWhy[5];  // why locks waited: no earlier test, beyond the tolerance, two near candidates, flickering, copy failed
// Called from the readback code in d3d8to9 / readback.inc: the tolerance, and the signature of the last
// small-target draw (consumed by the lock that reads it back).
extern "C" float ffxichainAsyncTolerance() { return g_asyncTolerance; }
extern "C" bool ffxichainTestData(float* data, unsigned* count) { memcpy(data, g_testData, sizeof(g_testData)); *count = g_testCount; return g_testCount > 0; }
// Hands the last test signature to the lock that reads the test back (once), and feeds the listing.
extern "C" bool ffxichainTestSignature(float* pos, unsigned* prims, unsigned* hash) {
    if (!g_testValid) return false;
    memcpy(pos, g_testPos, 12); *prims = g_testPrims; *hash = g_testHash; g_testValid = false;
    if (g_rbListUntil) {
        char key[96];
        sprintf_s(key, "texture %08lx  %4u tris  %s", g_testTex, g_testPrims, g_testUP ? "user-pointer" : "buffer");
        g_rbHashes.insert(g_testHash);
        RbGroup& gr = g_rbList[key];
        gr.tests++;
        bool seen = false;
        for (auto& q : gr.positions) if (fabsf(q[0] - pos[0]) < 0.5f && fabsf(q[1] - pos[1]) < 0.5f && fabsf(q[2] - pos[2]) < 0.5f) { seen = true; break; }
        if (!seen && gr.positions.size() < 400) gr.positions.push_back({ pos[0], pos[1], pos[2] });
    }
    return true;
}
// Once per frame while a readback listing runs; logs the groups when the 2 seconds are up.
static void rbListFrame() {
    if (!g_rbListUntil) return;
    g_rbListFrames++;
    if (GetTickCount() < g_rbListUntil) return;
    g_rbListUntil = 0;
    unsigned f = g_rbListFrames ? g_rbListFrames : 1, total = 0;
    for (auto& e : g_rbList) total += e.second.tests;
    char who[64]; windowTitle(who, sizeof(who));
    logf("[%s] readback tests over %u frames: %.1f per frame, %u kinds, %u distinct vertex data (positions: distinct within 0.5 over the 2 s)", who, f,
        (double)total / f, (unsigned)g_rbList.size(), (unsigned)g_rbHashes.size());
    g_rbHashes.clear();
    std::vector<std::pair<unsigned, std::string>> v;
    for (auto& e : g_rbList) v.push_back({ e.second.tests, e.first });
    std::sort(v.rbegin(), v.rend());
    for (auto& e : v) {
        RbGroup& gr = g_rbList[e.second];
        const auto& p0 = gr.positions[0];
        logf("  %6.1f per frame  %s  %u positions (first %.1f %.1f %.1f)", (double)e.first / f, e.second.c_str(), (unsigned)gr.positions.size(), p0[0], p0[1], p0[2]);
    }
    g_rbList.clear();
}
