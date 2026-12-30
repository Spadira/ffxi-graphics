// Hand-written table of the fxc-built SMAA shaders, included by post.inc. smaa_ffxi.hlsl is compiled once per
// pass and AAQuality preset (smaa<pass>_<vs|ps>_q<preset>.h); this picks passes 1 and 2 by preset at run time.
#include "smaa1_vs_q0.h"
#include "smaa1_ps_q0.h"
#include "smaa2_vs_q0.h"
#include "smaa2_ps_q0.h"
#include "smaa1_vs_q1.h"
#include "smaa1_ps_q1.h"
#include "smaa2_vs_q1.h"
#include "smaa2_ps_q1.h"
#include "smaa1_vs_q2.h"
#include "smaa1_ps_q2.h"
#include "smaa2_vs_q2.h"
#include "smaa2_ps_q2.h"
#include "smaa1_vs_q3.h"
#include "smaa1_ps_q3.h"
#include "smaa2_vs_q3.h"
#include "smaa2_ps_q3.h"
// SMAA edge (1) and weight (2) passes per preset: 0 low, 1 medium, 2 high, 3 ultra (pass 3 is the same for all,
// so it is built once as smaa3_vs.h / smaa3_ps.h)
static const BYTE* const g_smaaVSq[4][2] = { { g_smaa1_vs_q0, g_smaa2_vs_q0 }, { g_smaa1_vs_q1, g_smaa2_vs_q1 }, { g_smaa1_vs_q2, g_smaa2_vs_q2 }, { g_smaa1_vs_q3, g_smaa2_vs_q3 } };
static const BYTE* const g_smaaPSq[4][2] = { { g_smaa1_ps_q0, g_smaa2_ps_q0 }, { g_smaa1_ps_q1, g_smaa2_ps_q1 }, { g_smaa1_ps_q2, g_smaa2_ps_q2 }, { g_smaa1_ps_q3, g_smaa2_ps_q3 } };
