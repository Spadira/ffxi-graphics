// Normal game speed with smooth motion at any frame rate: 15, 30, 60, 75, 144, uncapped ([Fixes] GameSpeed).
//
// FFXI counts time in 60ths of a second and gives every frame at least one, so above 60 fps the world runs fast. Many of
// its routines also ease or count once per frame or per whole 60th, so correcting the count alone makes motion jitter.
// TrueFPS (SQLCommit, MIT licence, see LICENSE here) re-times each of those routines: the camera, characters, walking,
// effects, fades, menus. Its engine is the other headers in this folder, unchanged but for one marked place in smooth.h.
// This file is ours: it hosts that engine without Ashita, which TrueFPS itself needs.
//
// The frame rate: the game's own divisor (Windower's FrameRateDivisor) of 2 and up keeps working (30, 20, 15 fps ...).
// A divisor of 1 (60 fps) is lifted while [Chain] FrameLimit is above 60 or 0; our limiter then sets the rate.
//
// Built as its own object: the engine needs /EHa (it reads game memory under __try) and /fp:precise.
#include "watchdog.h"
#include "caret.h"
#include "smooth.h"
#include "anyfps.h"
#pragma comment(lib, "winmm.lib")

using namespace truefps;

static void (*s_log)(const char*);
static void say(const char* fmt, ...) {
    if (!s_log) return;
    char b[700]; va_list a; va_start(a, fmt); _vsnprintf_s(b, sizeof b, _TRUNCATE, fmt, a); va_end(a);
    s_log(b);
}

static Module s_game;
static SmoothSites s_sites;
static JumpSite s_steps[2];
static CallSite s_move;
static uintptr_t s_loop;          // the frame limiter's `mov ebp,[Sleep]`
static uint32_t s_sleepSlot;
static bool s_resolved, s_loopIn, s_running, s_refused;
static WatchdogSite s_dogSite; static WatchdogClock s_dog;
static CaretSite s_caretSite; static CaretClock s_caret;
static MenuCursorSite s_cursorSite[kMenuCursorCount]; static MenuCursorClock s_cursor[kMenuCursorCount];
static bool s_shutdownFound; static PacedCountdown s_shutdown;
static uintptr_t s_graceSlot; static PacedCountdown s_grace;
static int64_t s_lastFrame, s_logAt; static unsigned s_frames; static double s_ticks, s_real;
static bool s_lifted;

static void groupSaid(uint8_t i, const char* what) { say("game speed: %s %s", kGroups[i].name, what); }

bool anyFpsResolve(HMODULE game, void (*log)(const char*)) {
    s_log = log;
    anyFpsForget();
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g.frequency = f.QuadPart;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(game) + reinterpret_cast<const IMAGE_DOS_HEADER*>(game)->e_lfanew);
    s_game.base = reinterpret_cast<uintptr_t>(game); s_game.size = nt->OptionalHeader.SizeOfImage;
    const int64_t t0 = qpcNow();
    std::vector<uint8_t> image(s_game.size);
    for (size_t off = 0; off < s_game.size; off += 0x1000)   // unreadable pages stay zero
        readRaw(s_game.base + off, image.data() + off, (std::min)(size_t(0x1000), s_game.size - off));
    const uint8_t* d = image.data(); const size_t n = image.size();
    const auto u32 = [&](size_t at) { uint32_t v; std::memcpy(&v, d + at, 4); return v; };

    const auto loops = findAll(d, n, parsePattern(kLoopPattern)), apps = findAll(d, n, parsePattern(kAppPattern));
    const auto moves = findAll(d, n, parsePattern(kMovePattern)), steps = findAll(d, n, parsePattern(kStepPattern), 3);
    if (loops.size() != 1 || apps.size() != 1 || moves.size() != 1 || steps.size() != 2) {
        say("game fix GameSpeed: not applied (limiter %zu, divisor %zu, movement %zu, tick functions %zu found; 1, 1, 1, 2 expected: a game update?)",
            loops.size(), apps.size(), moves.size(), steps.size());
        return false;
    }
    const uint32_t app = u32(apps[0] + kAppImmOffset);
    s_loop = s_game.base + loops[0]; s_sleepSlot = u32(loops[0] + kLoopImmOffset);
    bool ok = s_game.contains(app, 4) && s_game.contains(s_sleepSlot, 4) && u32(moves[0] + kMoveImmOffset) == app;
    s_move.at = s_game.base + moves[0]; std::memcpy(s_move.original, d + moves[0], 5);
    for (int i = 0; i < 2; i++) {
        ok = ok && u32(steps[i] + kStepImmOffset) == app;
        s_steps[i].at = s_game.base + steps[i]; std::memcpy(s_steps[i].original, d + steps[i], 5);
        s_steps[i].pad = stepPadAt(s_steps[i].at);
        ok = ok && recordPad(s_steps[i]);
    }
    if (!ok) { say("game fix GameSpeed: not applied (the timing code is not as expected, or another tool holds it)"); return false; }
    g.appSlot = app; g_truefpsAppSlot = app;

    const ImageView view{d, n, s_game.base};
    const uintptr_t accessors[2] = {s_steps[0].at, s_steps[1].at};
    const size_t found = resolveSmooth(view, accessors, 2, s_sites);
    publishSmoothAddresses(s_sites);
    if (!setPolicyTable(s_sites.entries, s_sites.entryCount)) { say("game fix GameSpeed: not applied (the routine table does not fit)"); return false; }
    for (uint8_t i = 0; i < kGroupCount; i++)
        if (!s_sites.groups[i].found && !s_sites.groups[i].absent) say("game speed: %s stays on whole 60ths (%s)", kGroups[i].name, s_sites.groups[i].why.c_str());

    s_dogSite = resolveWatchdog(d, n, s_game.base);
    s_caretSite = resolveCaret(d, n, s_game.base);
    s_graceSlot = resolveCameraGrace(d, n, s_game.base);
    s_shutdownFound = resolveShutdownWait(d, n, s_game.base, app);
    size_t cursors = 0;
    for (size_t i = 0; i < kMenuCursorCount; i++) { s_cursorSite[i] = resolveMenuCursor(d, n, s_game.base, kMenuCursors[i]); cursors += s_cursorSite[i].ok(); }
    s_resolved = true;
    say("game fix GameSpeed: timing code found: %zu of %d routines smooth; server wait %s, chat cursor %s, camera %s, log-out wait %s, menu cursors %zu of %zu (%.0f ms)",
        found, int(groupsPresent(s_sites)), s_dogSite.ok() ? "yes" : "no", s_caretSite.ok() ? "yes" : "no", s_graceSlot ? "yes" : "no",
        s_shutdownFound ? "yes" : "no", cursors, kMenuCursorCount, double(qpcNow() - t0) * 1000 / double(g.frequency));
    return true;
}

void anyFpsForget() {
    const int64_t fq = g.frequency;
    smoothClockOff();
    g = State{}; g.frequency = fq;
    s_sites = SmoothSites{}; s_steps[0] = s_steps[1] = JumpSite{}; s_move = CallSite{};
    for (auto& x : g_truefpsGroupOffThread) x = 0;
    g_truefpsPolicyCount = 0; g_truefpsAppSlot = 0; g_truefpsEb0Ret = 0; g_truefpsStepInflight = 0;
    resetRetryClocks(); resetCounterCarries();
    s_dogSite = {}; s_dog = {}; s_caretSite = {}; s_caret = {}; s_graceSlot = 0; s_grace = {}; s_shutdownFound = false; s_shutdown = {};
    for (size_t i = 0; i < kMenuCursorCount; i++) { s_cursorSite[i] = {}; s_cursor[i] = {}; }
    s_resolved = s_loopIn = s_running = s_refused = s_lifted = false; s_lastFrame = 0;
}

bool anyFpsStale() {
    if (!s_resolved) return false;
    for (const auto& s : s_steps) if (s.state == JumpSite::State::Jump && bytesAre(s.at, s.original, 5)) return true;
    return false;
}

static uintptr_t timerNow() {
    uintptr_t app = 0, timer = 0;
    return readValue(g.appSlot, app) && app && readValue(app + kAppTimer, timer) ? timer : 0;
}
static bool stepsIn() { return s_steps[0].state == JumpSite::State::Jump && s_steps[1].state == JumpSite::State::Jump; }
static void refuse(const char* why) { s_refused = true; say("game fix GameSpeed: not applied (%s)", why); }

// The game's frame timer counts whole milliseconds: swap in the exact one, and the limiter's exact sleep.
static bool timerIn() {
    const uintptr_t timer = timerNow();
    if (!timer) return false;                      // the game has not made it yet
    if (g.timer && g.timer != timer) g.timer = 0;  // a new one; the old may be freed
    if (!g.timer) {
        uintptr_t vt = 0; std::string why;
        if (!readValue(timer, vt) || !verifyTimerVtable(vt, s_game, why)) { refuse(why.empty() ? "the frame timer could not be read" : why.c_str()); return false; }
        if (!swapTimer(timer, vt)) { refuse("the frame timer could not be switched"); return false; }
    }
    if (!s_loopIn) {
        g.sleepTarget = reinterpret_cast<uintptr_t>(&preciseSleep);
        if (!retargetSleepSlot(s_loop, s_sleepSlot, uint32_t(reinterpret_cast<uintptr_t>(&g.sleepTarget)))) {
            restoreTimer(timer); refuse("the frame limiter's code changed"); return false;
        }
        s_loopIn = true;
    }
    return true;
}

static void setDivisor(int32_t v) {
    uintptr_t app = 0;
    if (readValue(g.appSlot, app) && app) writeRaw(app + kAppDivisor, &v, 4);
}

static void stop() {
    if (!s_running && !anySitePatched(s_sites) && !anyJumpLeft(s_steps, 2) && !s_move.patched) return;
    smoothClockOff();
    if (s_running) { say("game speed: off, the game's own timing again"); s_running = false; }
    if (s_lifted) { if (divisorNow() == 0) setDivisor(1); s_lifted = false; }
    const bool out = stopSmoothPatches(s_sites, &groupSaid);
    removeCall(s_move, reinterpret_cast<uintptr_t>(&moveStub));
    if (out && !anySitePatched(s_sites)) removeJumps(s_steps, 2, reinterpret_cast<uintptr_t>(&stepStub));   // patched readers need the tick answers
}

// Counters the game steps once a frame outside its tick: held to native 30 fps time (see watchdog.h, caret.h).
static void counters(double sec) {
    const double native = sec * kNativeFramesPerSecond;
    uint32_t obj = 0, vt = 0, draw = 0; int32_t c = 0, held = 0;
    if (s_caretSite.ok() && g.frameSmooth) {
        if (readValue(s_caretSite.slot, obj) && obj && readValue(obj, vt) && vt && readValue(uintptr_t(vt) + 0x10, draw) &&
            s_caretSite.timer >= draw && s_caretSite.timer - draw < kCaretDrawReach && readValue(uintptr_t(obj) + kCaretCounterOffset, c)) {
            const int32_t phase = caretAdvance(s_caret, c, native);
            writeRaw(uintptr_t(obj) + kCaretCounterOffset, &phase, sizeof phase);
        }
    }
    for (size_t i = 0; i < kMenuCursorCount; i++) {
        const MenuCursorSite& s = s_cursorSite[i]; MenuCursorClock& m = s_cursor[i];
        uint32_t o = 0, v = 0, count = 0;
        if (!(g.frameSmooth && s.ok() && readValue(s.slot, o) && o && readValue(o, v) && v == s.vtable && readRaw(uintptr_t(o) + s.offset, &count, s.width))) { m = MenuCursorClock{}; continue; }
        if (m.object != o) m = MenuCursorClock{o, {}};
        const uint32_t phase = uint32_t(phaseAdvance(m.clock, count, native, kMenuCursorPeriod));
        writeRaw(uintptr_t(o) + s.offset, &phase, s.width);
    }
    uint32_t app = 0, state = 0;
    if (s_shutdownFound && readValue(g.appSlot, app) && app && readValue(uintptr_t(app) + kAppState, state) && state == kAppStateShutdown &&
        readValue(uintptr_t(app) + kAppShutdownCount, c)) {
        if (pacedCountdown(s_shutdown, c, sec, kSafetyPollsPerSecond, &held)) writeRaw(uintptr_t(app) + kAppShutdownCount, &held, sizeof held);
    } else s_shutdown = PacedCountdown{};
    if (s_graceSlot && g.frameSmooth) {
        if (readValue(s_graceSlot, c) && pacedCountdown(s_grace, c, sec, kNativeFramesPerSecond, &held)) writeRaw(s_graceSlot, &held, sizeof held);
    } else s_grace = PacedCountdown{};
    uint32_t dog = 0, put = 0;   // the lost-connection countdown: 120 s whatever the frame rate
    if (s_dogSite.ok() && readValue(s_dogSite.counter, dog) && watchdogCorrection(s_dog, dog, sec, s_dogSite.limit, &put))
        writeRaw(s_dogSite.counter, &put, sizeof put);
}

void anyFpsFrame(const AnyFpsFrame& in) {
    if (!s_resolved) return;
    const int64_t now = qpcNow();
    const double sec = s_lastFrame ? double(now - s_lastFrame) / double(g.frequency) : 0.0;
    s_lastFrame = now;
    if (!in.enabled || s_refused) { stop(); return; }
    if (!timerIn()) return;
    counters(sec);

    if (!stepsIn()) {
        const char* why = nullptr;
        g.stepThread = GetCurrentThreadId();
        if (!jumpsInstallable(s_steps, 2, reinterpret_cast<uintptr_t>(&stepStub), &why) ||
            installJumps(s_steps, 2, reinterpret_cast<uintptr_t>(&stepStub)) == PatchResult::Failed) {
            refuse(why ? why : "the tick functions could not be written"); return;
        }
    }
    if (!installCall(s_move, reinterpret_cast<uintptr_t>(&moveStub))) { refuse("the movement code could not be written"); stop(); return; }

    // The frame rate. FastCS and Windower write the divisor themselves; only a 1 is lifted, and put back when it should hold.
    const bool above60 = in.frameLimit <= 0 || in.frameLimit > 60;
    const int32_t div = divisorNow();
    if (above60 && div == 1) { setDivisor(0); s_lifted = true; }
    else if (!above60 && s_lifted) { if (div == 0) setDivisor(1); s_lifted = false; }

    g.smoothStep = true;
    runSmoothPatches(s_sites, &groupSaid);
    if (s_sites.sessionOver) { refuse("a game routine runs on another thread"); return; }
    g_truefpsSmoothMove = g.lastFrameTicks > 0.0f ? 1 : 0;
    // The cutscene speed-up: at least one 60th a frame, the game's own rule, so 300 fps plays five times as fast.
    float mean = 0.0f;
    for (int i = 0; i < g.spreader.count; i++) mean += g.spreader.hist[i];
    if (g.spreader.count) mean /= float(g.spreader.count);
    g.speed = in.cutsceneFast && mean > 0.05f && mean < 1.0f ? 1.0f / mean : 1.0f;

    if (!s_running) {
        s_running = true; s_logAt = now; s_frames = 0; s_ticks = s_real = 0;
        int on = 0; for (const auto& r : s_sites.groups) on += r.on;
        say("game speed: on, normal speed at any frame rate (%d of %d routines smooth so far; the game's divisor is %d%s)", on, int(groupsPresent(s_sites)), div,
            s_lifted ? ", lifted" : "");
    }
    if (g.speed == 1.0f && g.frameSmooth) { s_frames++; s_ticks += g.frame.s; s_real += sec; }
    if (now - s_logAt > 60 * g.frequency) {
        int on = 0; for (const auto& r : s_sites.groups) on += r.on;
        if (s_real > 0) say("game speed: %.1f fps, the world at %.1f 60ths a second (60 = normal), %d routines smooth, divisor %d, %ld off-thread reads, %ld cutscene moves helped",
                            s_frames / s_real, s_ticks / s_real, on, divisorNow(), long(g.offThreadSteps), long(g_truefpsEventBoosts));
        s_logAt = now; s_frames = 0; s_ticks = s_real = 0;
    }
}
