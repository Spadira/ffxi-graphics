// CPU sampling profiler for the game's render thread: create an empty file d3d9_profile in the game or log
// folder and for 5 s the settings thread samples the thread that calls Present about 1000 times a second
// (suspend, read its instruction pointer, resume; nothing else happens while it is suspended, so no lock
// can be held against us). Afterwards the samples are resolved to modules and logged: share of samples per
// module (FFXiMain = the game, LuaCore/Windower/addons, XIPivot, the driver, DXVK, the add-on) and, for
// the busiest modules, the hottest 4 KB code pages (offsets from the module base).
// The settings thread runs this itself when it finds the trigger file, so that thread is busy for the 5 s.
static void profileRun() {
    DWORD tid = g_presentThread;
    if (!tid) { logf("profile: no render thread yet"); return; }
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) { logf("profile: cannot open the render thread (%lu)", GetLastError()); return; }
    // 8000 samples is 5 s at 1 ms with room to spare; static to keep its 32 KB off the stack
    static DWORD samples[8000];
    int n = 0;
    // 1 ms timer resolution, or Sleep(1) sleeps a whole scheduler tick (~15 ms) and we get a fraction of the samples
    timeBeginPeriod(1);
    DWORD end = GetTickCount() + 5000;
    while (GetTickCount() < end && n < 8000) {
        if (SuspendThread(th) != (DWORD)-1) {
            CONTEXT c = {}; c.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(th, &c)) samples[n++] = c.Eip;  // 32-bit process: Eip is the instruction pointer
            ResumeThread(th);
        }
        Sleep(1);
    }
    timeEndPeriod(1);
    CloseHandle(th);
    // resolve after sampling (the loader lock is free again): module lookups take the loader lock, which the
    // suspended thread could have been holding
    std::map<std::string, unsigned> perModule;
    std::map<std::string, std::map<DWORD, unsigned>> pages;
    for (int i = 0; i < n; i++) {
        HMODULE m = 0;
        char name[MAX_PATH] = "(no module: JIT/heap)";
        DWORD off = samples[i];
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)samples[i], &m) && m) {
            char path[MAX_PATH];
            if (GetModuleFileNameA(m, path, MAX_PATH)) { const char* b = strrchr(path, '\\'); strcpy_s(name, b ? b + 1 : path); }
            off = samples[i] - (DWORD)(uintptr_t)m;
        }
        perModule[name]++;
        pages[name][off & ~0xFFFu]++;
    }
    // modules by sample count, busiest first
    std::vector<std::pair<unsigned, std::string>> v;
    for (auto& p : perModule) v.push_back({ p.second, p.first });
    std::sort(v.rbegin(), v.rend());
    logf("profile of the render thread: %d samples over 5 s", n);
    for (size_t i = 0; i < v.size() && i < 15; i++) {
        logf("  %5.1f%%  %s", 100.0 * v[i].first / (n ? n : 1), v[i].second.c_str());
        if (i < 4) {
            std::vector<std::pair<unsigned, DWORD>> pg;
            for (auto& p : pages[v[i].second]) pg.push_back({ p.second, p.first });
            std::sort(pg.rbegin(), pg.rend());
            char line[300]; int len = sprintf_s(line, "         hottest pages:");
            for (size_t k = 0; k < pg.size() && k < 6; k++) len += sprintf_s(line + len, sizeof(line) - len, " +%05lx %.1f%%", pg[k].second, 100.0 * pg[k].first / n);
            logf("%s", line);
        }
    }
}
