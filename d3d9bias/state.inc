// Shared state, grouped by feature. The render thread's hooks write most of it; the settings thread
// (settings.inc) writes the live ini values, which is why those are volatile. Rule tables are parsed and
// swapped on the render thread only (the settings thread just raises dirty flags), so a draw never sees a
// half-loaded list.

// [Bias] (live): Scale multiplies the game's DEPTHBIAS, Slope is the slope-scaled bias we add (negative =
// keep the caller's own), Proportional pushes unbiased draws back by that fraction of their distance.
static volatile float g_scale = 1.0f, g_slope = 1.0f, g_prop = 0.0f;
// The game's viewport, kept so applyViewport can re-send it with the proportional push when bias changes.
static Viewport g_gameVp;
static bool g_haveVp, g_biased, g_appliedBiased;
static float g_appliedProp;
static RENDERDOC_API_1_1_2* g_rdoc;
// Distinct non-zero depth biases the game has used, logged once each.
static float g_seen[16];
static int g_seenCount;

// One [Rules] / [AutoRules] / d3d9_hide.txt line. A draw is identified by its triangle count plus the
// texture id (a hash of the stage-0 texture's pixels, so it survives restarts). For [AutoRules], hasSlope
// doubles as the "always" flag (apply over the game's own bias too).
struct Rule { UINT prims; DWORD tex; float bias; float slope; bool hasSlope; };  // slope: optional 4th field
static std::unordered_map<DWORD, Rule> g_autoRules;  // [AutoRules], by texture id
static volatile LONG g_autoOn = 0, g_haloOn = 0;     // [Depth] AutoRules / LampHalos (live): the z-fight rules, the lamp-halo rules
// What we remember per texture pointer so the content hash is only taken once.
struct TexInfo { DWORD id; UINT w, h; D3DFORMAT fmt; };

// Render-thread state for the per-mesh rules. The settings thread only raises the dirty flags;
// the files are parsed on the render thread so the rule tables never change mid-draw.
static float g_sentBias;  // DEPTHBIAS last sent on the game's behalf, restored after a rule draw
static IDirect3DBaseTexture9* g_curBase;  // texture bound to stage 0; its id is hashed on demand
static DWORD g_curTex;    // id of g_curBase, valid while g_curTexValid
static bool g_curTexValid;
static bool g_logRenderStates;  // [Debug] LogRenderStates=1: log first sightings of render states
static std::map<void*, TexInfo> g_texIds;
static std::vector<Rule> g_rules;
static std::vector<Rule> g_hide;
static UINT g_listPrims;
static DWORD g_listUntil;
static std::map<DWORD, unsigned> g_listSeen;
static const UINT LIST_BIASED = 0xFFFFFFFF;
static const UINT LIST_SOLID = 0xFFFFFFFD;  // d3d9_list.txt "solid"
static std::map<unsigned long long, unsigned> g_listSolidSeen;
// d3d9_list.txt "all": every 3D scene draw for 2 seconds, grouped by texture, triangle count, kind (user
// pointer or buffer) and blending, to find what makes an area slow. Logged by draws and by triangles.
static const UINT LIST_ALL = 0xFFFFFFFB;
struct ListAll { unsigned draws; unsigned long long tris; };
static std::map<std::string, ListAll> g_listAllSeen;
static unsigned g_listAllFrames;
static const UINT LIST_BLEND = 0xFFFFFFFE;   // d3d9_list.txt "blend": list blended no-depth-write draws
static DWORD g_zwrite = 1, g_blendOn, g_srcBlend = 2, g_dstBlend = 1, g_zfunc = 4;
static std::map<std::string, unsigned> g_listBlendSeen;
static unsigned g_drawsSinceClear;  // draws since the last Clear (depth test logging)
static unsigned g_frameDraws, g_statDraws;  // draws this frame / since the last frame stats line
// [Shadows] (live): Bias = ZBIAS units given to blended draws that write no depth and carry no bias
// of their own, when their blend pair is Src/Dst (the game's shadows), so they sit on top of
// ground decals. Bias 0 = off.
static volatile int g_shadowBias, g_shadowSrc = -1, g_shadowDst = -1;
// [Shadows] Slope (live): slope-scaled bias for the same draws, so the lift grows on steep ground.
static volatile float g_shadowSlope;
static DWORD g_sentSlope;  // last SLOPESCALEDEPTHBIAS value sent to the device, restored after a shadow
// [Shadows] DrawLast (live): shadows write no depth, so ground decals drawn after them paint over
// them. With DrawLast = 1 each shadow draw is recorded (full device state + its vertices) and
// replayed at the end of the 3D scene (the frame's second depth clear, before the UI), on top.
static volatile int g_shadowLast;
static bool g_isShadow;  // set by beforeDraw for the current draw
struct DeferredDraw {
    IDirect3DStateBlock9* sb; int kind; D3DPRIMITIVETYPE t;
    INT base; UINT a, b, c, n; D3DFORMAT ifmt; UINT stride;
    std::vector<BYTE> verts, idx;
    // State blocks do not hold the render target or depth buffer, and the replay drew shadows over
    // everything, so the depth-related state is also recorded and re-applied by hand.
    IDirect3DSurface9* rt, * ds; D3DVIEWPORT9 vp; D3DMATRIX xf[3]; DWORD fvf;
    IDirect3DVertexShader9* vs; float vsc[96][4]; DWORD rs[6];
};
static const D3DRENDERSTATETYPE kDeferRS[6] = { D3DRS_ZENABLE, D3DRS_ZFUNC, D3DRS_ZWRITEENABLE,
    D3DRS_DEPTHBIAS, D3DRS_SLOPESCALEDEPTHBIAS, D3DRS_CULLMODE };
static const D3DTRANSFORMSTATETYPE kDeferXF[3] = { D3DTS_WORLD, D3DTS_VIEW, D3DTS_PROJECTION };
static int g_deferLogFlushes;  // flushes left to log in detail
static std::vector<DeferredDraw> g_deferred;
static unsigned g_deferredKinds[4], g_deferredFrames;  // d3d9_list.txt "0": list every biased draw instead
static std::map<unsigned long long, unsigned> g_listBiasedSeen;
static volatile LONG g_rulesDirty = 1, g_hideDirty = 1, g_listDirty;

// Light softening state. The settings thread writes the values and raises g_lightsDirty; the
// render thread re-sends every light the game has set, so a change shows without a restart.
static volatile LONG g_lightsDirty;
static volatile bool g_lightOn;
static volatile float g_lightFade = 0.1f, g_lightRange = 3.0f;
static std::map<DWORD, D3DLIGHT9> g_lights;  // game's own light per index
// Lamp sharing ([Lights] Share = N, live): FFXI picks a few lights per mesh, so a lamp lights one wall
// piece and not the next, which per-pixel lighting shows as a straight cut along the seam (and the pick
// changes as the camera turns). The N point lights nearest the camera last frame are added to every lit
// draw that lacks them, within the device's active light limit. 0 = off.
static volatile int g_shareMax;                // [Lights] Share
static std::map<DWORD, bool> g_lightEnabled;   // game's own enable state per index
static std::vector<D3DLIGHT9> g_frameLamps;    // distinct point/spot lights the game set this frame
static std::vector<D3DLIGHT9> g_shared;        // lamps being shared this frame (from last frame)
static D3DLIGHT9 g_slotSent[8];                // what each shared slot (SHARE_BASE + i) holds on the device (unsoftened)
static size_t g_shareGameN;                    // g_shared[0, g_shareGameN): the game's lamps; after: this mesh's zone / texture lamps
static float g_glowPickAt[3] = { 1e30f, 0, 0 };  // mesh origin the zone / texture lamps were last picked for
static float g_cam[3];
static DWORD g_maxLights = 8, g_sharedMask, g_sharedSent;
static unsigned g_lightVer = 1, g_appliedVer;
static bool g_lighting = true;
static const DWORD SHARE_BASE = 1000;  // light indices used for the shared lamps
static DWORD g_shareLogTime;


// Vertex-shader lamps. Bump-mapped surfaces are lit in FFXI's vertex shaders instead (0-4 lamps per mesh
// in c11-c18, hard range cutoff per vertex). With Share on, those draws all run the game's 4-lamp shader,
// and lamp slots the game left empty are filled with the lamps nearest the mesh (moved into the mesh's own
// space); every lamp's range there is widened by [Lights] RangeScale.
// Positions are kept in world space; a mesh's world matrix is recovered as
// WVP (c0-c3) * inverse(view * projection).
struct Lamp { double p[3]; float c[3]; float r2; };
static float g_vsc[19][4];                     // game's own values of c0-c18
static float g_devVSC[19][4];                  // c0-c18 as last sent to the device (game values, or our lamps)
static volatile float g_lampBoost = 1.0f;      // [Bump] LampBoost: shader lamp brightness multiplier (live)
static std::map<void*, int> g_vsLightCount;    // lit shaders -> number of lamps they read
static void* g_vs4;                            // the game's 4-lamp shader
static void* g_vsGame;                         // shader the game bound
static bool g_vsSwapped, g_vsMatDirty = true, g_vsGameDirty = true, g_vsNeedWrite = true;
static double g_view[16], g_proj[16], g_invVP[16];
static bool g_vpDirty = true, g_vpOk;
static std::vector<Lamp> g_vsFrameLamps, g_vsShared;
static volatile float g_lampMemSecs;
static unsigned g_vsSharedVer = 1, g_vsWrittenVer;
static double g_world[16], g_invWorld[16], g_worldScale = 1.0;
static bool g_worldOk;
static float g_worldT[3];                      // D3DTS_WORLD translation (fixed-function mesh origin)

// Texture lamps ([Glow], live): "name = <texture id hex> <red> <green> <blue> <range> [<height>]" puts a point
// lamp at every mesh drawn with that texture (the home point crystal), raised by height (world units), with the
// game's lamp falloff (colour / distance squared, cut off at range). They light fixed-function and shader draws
// like the game's own lamps, whatever [Lights] Share is, while the camera is near them.
struct GlowRule { DWORD tex; float c[3]; float range, height; };
static std::vector<GlowRule> g_glowRules;
static volatile LONG g_glowDirty = 1;
struct GlowSeen { Lamp l; DWORD seen; };
static std::vector<GlowSeen> g_glowSeen;  // where those textures were drawn (kept a second)
static std::vector<Lamp> g_glowLamps;     // the ones near the camera, lit this frame

// Zone lamps ([ZoneLights], live): lamp fixtures FFXI draws only as glow sprites, and home points / survival guides /
// waypoints, become point lamps like the [Glow] ones (zonelamps.h, data ffxi_zonelights.txt from the XI Model Viewer
// lists + xi-tools: xiviewer_zonelights_pack.py). Enable (1), Strength (fixtures, x the game's own day/night lamp
// scale), HomePoints (home points & co.), DarkLamps (lamps the game leaves dark while their copies are lit), Max (lamps per frame, nearest the camera).
#define ZL_LOG(...) logf(__VA_ARGS__)
#include "zonelamps.h"
// Max is the pool (lamps lit in the whole view), Reach how far from the camera they are on; each mesh then takes the pool
// lamps nearest itself (shader draws in writeShaderLamps, fixed-function draws in shareLamps), so what lights an object
// does not change as the camera moves.
// Flag and lamp-halo depth pulls ([FlagRules], [PullRules], [Depth] Flags / FlagPull / LampHalos / HaloPull).
static const float AUTO_MAX_BIAS = 9.0f;  // above the largest [AutoRules] bias (zfight_rules.py stacks layers to 8)
static std::unordered_map<unsigned long long, float> g_flagRules;  // [FlagRules] / [PullRules]: (triangles << 32) | texture id -> yalms (< 0: FlagPull)
static volatile float g_flagPull = 0.2f; static volatile LONG g_flagOn = 1; static unsigned g_flagHits, g_flagLogged;  // [Depth] Flags / FlagPull
static volatile float g_zlPeak = 0.5f;  // [ZoneLights] HomePointMax (live)
static volatile float g_haloPull = 0.0f; static unsigned g_haloSeen, g_haloHits, g_haloLogged;  // [Depth] HaloPull
static volatile LONG g_zlOn = 1; static volatile float g_zlDark = 1.0f, g_zlStrength = 0.0f, g_zlNpc = 1.0f, g_zlReach = 200.0f; static volatile LONG g_zlMax = 96;
static const size_t GLOW_POOL = 128;

// How many distinct light setups have been logged (the first 64 only).
static int g_lightsLogged;

// Bump mapping ([Bump] Strength in the ini, live): the game's environment bump matrix
// (BUMPENVMAT00..11) is multiplied by the strength, so bumpy surfaces look deeper.
// The first sightings of bump operations and matrix values are logged.
static volatile float g_bumpStrength = 1.0f;
static volatile float g_bumpAmbient = 0.0f;
static void* g_bumpPS;  // our adjustable copy of the game's normal-map pixel shader (bump.hlsl)
static void* g_curPS;  // the pixel shader the game last bound (g_curVS lives in ffstate.inc)
static void* g_gameBumpPS;  // the game's own normal-map shader (what the game binds; we may draw with g_bumpPS)
// [Bump] Relief (relief.inc, live): the pair that draws normal-mapped surfaces the right way round, Shade and Lamps
// (how much the bumps show in ambient and lamp light), Extend (relief for zone surfaces the game gives none; 0 = off).
static void *g_relVS, *g_relPS;
static volatile LONG g_relief;
static volatile float g_relShade = 0.5f, g_relLamps = 1.0f, g_relExtend = 0.0f;
static IDirect3DBaseTexture9* g_curTex1;  // the stage-1 texture the game bound (its normal map)
static bool bumpSwapOn() { return g_bumpPS && g_gameBumpPS && g_bumpStrength != 1.0f; }
// The shader that should really be on the device for one the game asked for.
static void* boundPS(void* shader) { return shader && shader == g_gameBumpPS && bumpSwapOn() ? g_bumpPS : shader; }
// Per-pixel bump lighting ([Bump] PerPixel, live): draws with a game lit shader and the normal-map
// shader run bumppp.hlsl (vs_3_0/ps_3_0) instead, with lamps and sun lit per pixel through the
// normal map. [Bump] LampFade = fraction of each lamp's range over which it fades out.
static volatile LONG g_perPixel = 1;
static volatile float g_lampFade = 0.25f;
static void* g_ppVS;
static void* g_ppPS;
static int g_ppState;  // 0 = device holds the game's shaders, 1 = ours, 2 = mixed
static bool g_ppLogged;
static volatile LONG g_bumpDirty;
static volatile LONG g_sharpDirty;  // [Mips] Sharpen / FoliageSharpen changed: re-send every stage's bias
static DWORD g_bumpMat[8][4];       // game's own matrix values per stage
static bool g_bumpMatSet[8][4];
static int g_bumpLogged;

// Debug listings started by trigger files; the settings thread finds the file, the render thread does the work.
static volatile DWORD g_rbListUntil;  // readback listing running until this tick
static char g_listFile[MAX_PATH];  // d3d9_list.txt, or d3d9_list_<character>.txt

// Per-draw flags shared between beforeDraw, the per-pixel path and the shadow code.
static bool g_drawIsShadow, g_shadowLifted;  // this draw is a shadow decal; it went through the lift shader
static volatile LONG g_stateDirty;  // a state block was applied: re-read the device before the next draw
// rbshot.inc trigger, and the current user-pointer draw's vertices for glowlog.inc.
static volatile LONG g_rbsWant;
static const void* g_glUPV; static UINT g_glUPStride;  // the current user-pointer draw's vertices (glowlog.inc)


// The last projection set was a perspective one / a draw used it this frame (scene post-processing runs
// only on frames with 3D, so PlayOnline's 2D screens are left alone).
static bool g_projPersp, g_frame3D;
// The render thread's id (profile.inc samples it) and the game's unjittered projection (ao.inc, lamp memory).
static volatile DWORD g_presentThread;  // the render thread (profile.inc samples it)
static float g_aoProj[16];  // ao.inc
static bool g_aoHaveProj;

// Depth test ([Debug] DepthTest = 1, read at game start): checks whether the scene depth can be
// read back (INTZ depth texture), and if so swaps the device's own depth buffer for a readable one.
// With d3d9_depthview present (holds a contrast, default 50) the depth is drawn over the screen.
// FFXI clears depth again partway through a frame (before the UI), which would wipe the scene.
// [Debug] DepthFreeze = k (live): the first k depth clears of a frame go to the readable buffer;
// at clear k+1 the game is moved onto its own buffer for the rest of the frame, so the readable
// one keeps the scene. Clears are logged for 3 frames each time the depth view is switched on.
static volatile int g_depthFreezeAt = 1;
static bool g_depthFrozen;
static int g_zClears, g_clearLogFrames;
static bool g_depthTest;
static D3DFORMAT g_depthFmt = D3DFMT_UNKNOWN;
static IDirect3DSurface9* g_gameDS;        // the device's own depth surface (one reference held)
static IDirect3DTexture9* g_depthTex;      // readable replacement
static IDirect3DSurface9* g_depthSurf;
static IDirect3DPixelShader9* g_depthViewPS;
static float g_depthView;                  // overlay contrast, 0 = off
static unsigned g_depthFrames;
