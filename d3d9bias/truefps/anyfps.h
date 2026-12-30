// Normal game speed with smooth motion at any frame rate ([Fixes] GameSpeed). See anyfps.cpp.
#pragma once
#include <windows.h>

struct AnyFpsFrame {
    bool enabled;        // [Fixes] GameSpeed, live
    bool cutsceneFast;   // the cutscene speed-up is on (FastCS): every frame counts as at least a 60th, as in the game itself
    long frameLimit;     // [Chain] FrameLimit in force (0 = none): above 60 or none, the game's own 60 fps hold is lifted
};
// Finds the game's timing code in a freshly loaded FFXiMain.dll. Writes nothing. Call it again after a reload.
bool anyFpsResolve(HMODULE game, void (*log)(const char*));
// Once a frame at Present, on the game's thread, with the module resolved above still loaded.
void anyFpsFrame(const AnyFpsFrame& in);
// The module is gone (the game went back to PlayOnline): forget every address in it.
void anyFpsForget();
// The game's code was replaced under us (reloaded at the same address): resolve again.
bool anyFpsStale();
