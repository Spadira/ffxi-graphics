// Asynchronous render-target readback at the D3D9 level: IDirect3DSurface9::LockRect/UnlockRect are hooked,
// so it works the same behind either D3D8 front end (d3d8to9 or DXVK's d3d8). Moved here from d3d8to9.
// Asynchronous render-target readback ([Chain] AsyncReadback, live, default on). FFXI reads small render
// targets back to the CPU dozens of times a frame (visibility tests: draw, copy, lock, count pixels); every
// lock makes the CPU wait for the GPU to finish everything queued, which made some areas lose half their
// frame time. Instead each such lock queues a GPU->system memory copy (GetRenderTargetData into a 3-frame
// ring) and returns the same lock's result from 2 frames earlier, which is long finished. Locks are matched
// by their order within the frame. The first frames, and any change of size or format, use the normal
// (waiting) lock.
// This file owns the IDirect3DSurface9 LockRect/UnlockRect hooks. Every surface lock goes through h_SurfLock:
// readback dedupe first (dedupe.inc), then the asynchronous answer, then the real lock (with perf.inc's mip-level
// tracking and the perf / slow-frame timing around it).
struct ReadbackSlot { IDirect3DSurface9 *sys = nullptr; UINT w = 0, h = 0; D3DFORMAT fmt = D3DFMT_UNKNOWN; unsigned frame = 0; bool valid = false; float pos[3] = {}; unsigned prims = 0, hash = 0;  // sys: the system-memory copy; pos/prims/hash: the test's signature
	float data[32] = {}; unsigned count = 0;              // the test's vertex data (its sampled spot)
	unsigned sum = 0, prevSum = 0; bool hasSum = false, hasPrev = false, prevExact = false;  // this result / its predecessor's (and whether it was the identical test)
	int changes = 0; unsigned lastChange = 0, syncUntil = 0;  // flicker detection, carried along the matches
	bool checkAnswer = false; unsigned answer = 0;         // answered late, and with which result (checked 2 frames later)
};
static const int RB_FRAMES = 3, RB_SLOTS = 256;  // this frame's copy, last frame's, and the one from 2 frames ago that answers; up to 256 tests a frame
static ReadbackSlot g_rb[RB_FRAMES][RB_SLOTS];
static std::vector<BYTE> g_rbBuffer;  // the answer handed to the game, valid until the next answered lock
static unsigned g_rbFrame = ~0u;  // frame the order below counts in
static int g_rbIndex;  // order of the next lock within the frame
static IDirect3DSurface9 *g_rbLocked;  // the surface whose lock was answered from the ring
// The shared movement: FFXI's tests come as a grid of the same quad sampling nearby spots, which all shift together
// as the camera moves; over 2 frames a test can land as near its neighbour's old spot as its own. The shift of the
// last followed test predicts the next one's, and a test whose predicted spot matches one earlier test is followed.
static float g_rbDelta[32];
static unsigned g_rbDeltaCount, g_rbDeltaFrame;
// Seeding it: the shift of a test from the test in the same order 2 frames earlier; when two tests in a row shifted
// alike, that shift is the shared movement (tests in a changed order disagree and seed nothing).
static float g_rbOrderDelta[32];
static unsigned g_rbOrderCount, g_rbOrderFrame = ~0u;
static int g_rbOrderIndex = -1;
// Tests are followed from frame to frame: a test is matched to the test 2 frames earlier with the same or the
// nearest vertex data (its sampled spot moves a little as the camera or the object moves), within the
// tolerance and clearly nearer than any other. Flickering tests (a light measuring its own glow, which FFXI
// feeds back into the glow, oscillates when answered late) are found along those matches: after 3 changed
// answers in quick succession, the test and whatever it is matched to are read directly for 3600 frames (about a minute); an identical test changing its answer once is enough.

// Formats a test can come in; 0 = not handled, read directly.
static UINT bytesPerPixel(D3DFORMAT f)
{
	switch (f)
	{
	case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_A8B8G8R8: case D3DFMT_X8B8G8R8: case D3DFMT_A2R10G10B10: case D3DFMT_R32F: return 4;
	case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_R16F: return 2;
	default: return 0;
	}
}

// Late answers are checked once the test's own copy is in (2 frames later, at the start of the frame that
// matches it). A test whose true result differed from the answer it was given (a neighbour's: a dark window glow
// answered with its lit neighbour's result, by the shared movement or the nearest match, which blinks or stays lit) gets the flicker mark, so whatever follows it is read
// directly for about a minute.
static void rbCheckFollows(unsigned frame)
{
	for (auto &ring : g_rb)
		for (ReadbackSlot &s : ring)
		{
			if (!s.checkAnswer || frame - s.frame < 2) continue;
			s.checkAnswer = false;
			UINT bpp = bytesPerPixel(s.fmt), pitch = s.w * bpp;
			D3DLOCKED_RECT lr;
			if (!s.valid || !s.sys || !bpp || FAILED(s.sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) continue;
			// FNV-1a over the copy, against the hash of what we answered
			unsigned sum = 2166136261u;
			for (UINT y = 0; y < s.h; y++)
			{
				const BYTE *row = (const BYTE *)lr.pBits + (size_t)y * lr.Pitch;
				for (UINT x = 0; x < pitch; x++) sum = (sum ^ row[x]) * 16777619u;
			}
			s.sys->UnlockRect();
			if (sum == s.answer) continue;
			g_asyncWrongFollow++;
			s.syncUntil = frame + 3600; s.changes = 0;
		}
}
// For every surface lock the dedupe didn't answer. True: answered from the ring (no wait). False: do the real,
// waiting lock.
static bool rbAsyncLock(IDirect3DSurface9 *surface, D3DLOCKED_RECT *out, const RECT *rect, DWORD flags)
{
	D3DSURFACE_DESC d = {};
	surface->GetDesc(&d);
	UINT bpp = bytesPerPixel(d.Format);
	if (!(d.Usage & D3DUSAGE_RENDERTARGET) || d.Pool != D3DPOOL_DEFAULT || d.MultiSampleType != D3DMULTISAMPLE_NONE || d.Width > 256 || d.Height > 256 || !bpp)
		return false;  // not a readback test (our own system-memory locks come through here too)
	// the test's signature is taken (and listed) whether or not the readback is answered early
	float pos[3]; unsigned prims, hash;
	bool haveSig = ffxichainTestSignature(pos, &prims, &hash);
	if (!ffxichainAsyncReadback() || !out || (flags & D3DLOCK_DISCARD))
		return false;
	if (!haveSig)
		return false;  // no test shape seen: read it directly
	float tdata[32]; unsigned tcount = 0;
	ffxichainTestData(tdata, &tcount);
	unsigned frame = ffxichainFrame();
	// first lock of a new frame: restart the order, and check the late answers whose own copies are now in
	if (frame != g_rbFrame) { g_rbFrame = frame; g_rbIndex = 0; rbCheckFollows(frame); }
	int k = g_rbIndex++;
	if (k >= RB_SLOTS)
		return false;
	IDirect3DDevice9 *dev = nullptr;
	if (FAILED(surface->GetDevice(&dev)) || !dev)
		return false;
	// queue this frame's copy (the slot's surface is recreated when the size or format changed)
	ReadbackSlot &cur = g_rb[frame % RB_FRAMES][k];
	if (!cur.sys || cur.w != d.Width || cur.h != d.Height || cur.fmt != d.Format)
	{
		if (cur.sys) cur.sys->Release();
		cur = ReadbackSlot();
		if (SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &cur.sys, nullptr)))
		{ cur.w = d.Width; cur.h = d.Height; cur.fmt = d.Format; }
	}
	bool queued = cur.sys && SUCCEEDED(dev->GetRenderTargetData(surface, cur.sys));
	cur.frame = frame; cur.valid = queued;
	memcpy(cur.pos, pos, sizeof(pos)); cur.prims = prims; cur.hash = hash;
	memcpy(cur.data, tdata, sizeof(tdata)); cur.count = tcount;
	cur.hasSum = cur.hasPrev = false; cur.changes = 0; cur.lastChange = 0; cur.syncUntil = 0; cur.checkAnswer = false;
	dev->Release();
	// the same test 2 frames ago: identical vertex data, or the nearest within the tolerance (largest difference
	// of any vertex value) and clearly nearer than the next candidate
	float tol = ffxichainAsyncTolerance();
	ReadbackSlot *best = nullptr, *pbest = nullptr;
	float bestD = 0, secondD = 1e30f, pbestD = 0, psecondD = 1e30f;
	{
		// seeding the shared movement: this test's shift from the test in the same order 2 frames ago; the previous
		// test in order shifted alike (within half the tolerance) and the shift is modest (5x the tolerance): that is
		// the shared movement, set at most once a frame this way
		ReadbackSlot &ok = g_rb[(frame + RB_FRAMES - 2) % RB_FRAMES][k];
		bool same = ok.valid && ok.frame == frame - 2 && ok.prims == prims && ok.count == tcount && tcount && ok.w == d.Width && ok.h == d.Height && ok.fmt == d.Format;
		float od[32] = {}, big = 0, agree = 0;
		for (unsigned j = 0; same && j < tcount; j++)
		{
			od[j] = tdata[j] - ok.data[j];
			float a = fabsf(od[j]); if (!(a <= big)) big = a;
			float b = fabsf(od[j] - g_rbOrderDelta[j]); if (!(b <= agree)) agree = b;
		}
		bool prevOk = g_rbOrderFrame == frame && g_rbOrderIndex == k - 1 && g_rbOrderCount == tcount;
		if (same && prevOk && big <= tol * 5 && agree <= tol * 0.5f && !(g_rbDeltaCount == tcount && g_rbDeltaFrame == frame))
		{ memcpy(g_rbDelta, od, sizeof(od)); g_rbDeltaCount = tcount; g_rbDeltaFrame = frame; }
		if (same) { memcpy(g_rbOrderDelta, od, sizeof(od)); g_rbOrderCount = tcount; g_rbOrderFrame = frame; g_rbOrderIndex = k; }
		else g_rbOrderIndex = -1;
	}
	// the shared movement can predict this test if it was set within the last 2 frames for this vertex count
	bool pred = g_asyncFollow && g_rbDeltaCount == tcount && tcount && frame - g_rbDeltaFrame <= 2;

	// candidates: every test 2 frames ago of the same shape. dd is the largest vertex difference (0 for the same
	// hash); best and runner-up are kept, and the same for the spot predicted by the shared movement.
	for (int i = 0; i < RB_SLOTS; i++)
	{
		ReadbackSlot &o = g_rb[(frame + RB_FRAMES - 2) % RB_FRAMES][i];
		if (!o.valid || o.frame != frame - 2 || o.prims != prims || o.count != tcount || o.w != d.Width || o.h != d.Height || o.fmt != d.Format)
			continue;
		float dd = 0;
		if (o.hash != hash)
		{
			for (unsigned j = 0; j < tcount; j++) { float x = fabsf(o.data[j] - tdata[j]); if (!(x <= dd)) dd = x; }  // NaN counts as far
			if (tcount == 0) dd = 1e30f;
		}
		if (!best || dd < bestD) { if (best) secondD = bestD; best = &o; bestD = dd; }
		else if (dd < secondD) secondD = dd;
		if (pred)
		{
			float pd = 0;
			for (unsigned j = 0; j < tcount; j++) { float x = fabsf(o.data[j] + g_rbDelta[j] - tdata[j]); if (!(x <= pd)) pd = x; }
			if (!pbest || pd < pbestD) { if (pbest) psecondD = pbestD; pbest = &o; pbestD = pd; }
			else if (pd < psecondD) psecondD = pd;
		}
	}
	// exact: the same data; nearby: within the tolerance and clearly nearer than the runner-up
	bool exact = best && bestD == 0;
	bool nearby = best && bestD <= tol && secondD > bestD * 2 + tol * 0.5f;
	// and only the test in the same order 2 frames earlier: order and predicted spot must agree
	if (!exact && !nearby && pbest == &g_rb[(frame + RB_FRAMES - 2) % RB_FRAMES][k] && tol > 0 && pbestD <= tol * 0.5f && psecondD > pbestD * 2 + tol * 0.5f)
	{   // followed by the shared movement (bounded: a jump of the whole view is not followed)
		float moved = 0;
		for (unsigned j = 0; j < tcount; j++) { float x = fabsf(pbest->data[j] - tdata[j]); if (!(x <= moved)) moved = x; }
		if (moved <= tol * 5) { best = pbest; bestD = moved; nearby = true; g_asyncPredicted++; }
	}
	// a match updates the shared movement for the tests after it
	if (best && (exact || nearby) && best->count == tcount)
	{
		for (unsigned j = 0; j < tcount; j++) g_rbDelta[j] = tdata[j] - best->data[j];
		g_rbDeltaCount = tcount; g_rbDeltaFrame = frame;
	}
	if (best && (exact || nearby) && best->syncUntil > frame)
	{   // a flickering test: read it directly, and keep the mark on this frame's copy
		cur.syncUntil = best->syncUntil; cur.changes = best->changes; cur.lastChange = best->lastChange;
		g_asyncWhy[3]++;
		ffxichainAsyncStats(0, 1);
		return false;
	}
	// no match or no copy: read directly. g_asyncWhy: 0 no earlier test of that shape, 1 moved beyond the tolerance,
	// 2 two candidates equally near, 4 copy not queued (3, flickering, is counted above)
	ReadbackSlot &old = best ? *best : g_rb[(frame + RB_FRAMES - 2) % RB_FRAMES][k];
	if (!queued || !best || !(exact || nearby))
	{
		g_asyncWhy[!queued ? 4 : !best ? 0 : (exact || nearby) ? 4 : bestD > tol ? 1 : 2]++;
		ffxichainAsyncStats(0, 1);
		return false;
	}
	// the answer: the matched test's copy from 2 frames ago, long finished on the GPU, so this lock never waits
	D3DLOCKED_RECT lr;
	if (FAILED(old.sys->LockRect(&lr, nullptr, D3DLOCK_READONLY)))
		return false;
	UINT pitch = d.Width * bpp;
	g_rbBuffer.resize((size_t)pitch * d.Height);
	for (UINT y = 0; y < d.Height; y++)
		memcpy(&g_rbBuffer[(size_t)y * pitch], (BYTE *)lr.pBits + (size_t)y * lr.Pitch, pitch);
	old.sys->UnlockRect();
	// hash of the answer, for flicker detection and the check 2 frames later
	unsigned sum = 2166136261u;
	for (BYTE b : g_rbBuffer) sum = (sum ^ b) * 16777619u;
	old.sum = sum; old.hasSum = true;
	// flicker along the matches: the answer changed while the test was followed
	cur.changes = old.changes; cur.lastChange = old.lastChange; cur.syncUntil = old.syncUntil;
	if (old.hasPrev && old.prevSum != sum)  // the answer changed along the matches (a moving object's visibility changes now and then, a flickering light nearly every frame)
	{
		if (frame - cur.lastChange > 10) cur.changes = 0;  // changes must come close together: 3 within ~half a second
		cur.lastChange = frame;
		// an identical test whose answer changed: something animates at that spot (a light) - mark it at once;
		// a followed (moving) test: only when its answer keeps changing (3 times in quick succession)
		if (old.prevExact || ++cur.changes >= 3) { cur.syncUntil = frame + 3600; cur.changes = 0; }
	}
	cur.prevSum = sum; cur.hasPrev = true; cur.prevExact = exact;
	cur.checkAnswer = true; cur.answer = sum;
	out->Pitch = (INT)pitch;
	out->pBits = &g_rbBuffer[0] + (rect ? (size_t)rect->top * pitch + (size_t)rect->left * bpp : 0);
	g_rbLocked = surface;
	ffxichainAsyncStats(1, 0);
	return true;
}

typedef HRESULT(STDMETHODCALLTYPE* SurfLock_t)(IDirect3DSurface9*, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT(STDMETHODCALLTYPE* SurfUnlock_t)(IDirect3DSurface9*);
static SurfLock_t o_SurfLock;
static SurfUnlock_t o_SurfUnlock;
// Every IDirect3DSurface9::LockRect in the process. Order: a dedupe repeat answer, the asynchronous answer, the
// real lock. Perf and slow-frame timing cover only the real lock.
static HRESULT STDMETHODCALLTYPE h_SurfLock(IDirect3DSurface9* self, D3DLOCKED_RECT* out, const RECT* rect, DWORD flags) {
    sbFlushC(122);  // a waiting shadow batch draws into a surface that may be this one
    if (dupLock(self, out, rect, flags)) return D3D_OK;
    if (rbAsyncLock(self, out, rect, flags)) { dupAfterLock(self, out, rect, false); return D3D_OK; }
    double t0 = g_perfOn || g_spikesOn ? perfNow() : 0;
    HRESULT hr = o_SurfLock(self, out, rect, flags);
    if (SUCCEEDED(hr)) surfLevelLocked(self, out, rect, flags);  // mip level writes, for the cut-out rebuild (perf.inc)
    if (SUCCEEDED(hr)) dupAfterLock(self, out, rect, true); else g_dupKeyValid = false;
    if (t0 > 0 && g_spikesOn) { g_spkLocks++; g_spkLockMs += perfNow() - t0; }
    if (!g_perfOn) t0 = 0;  // t0 may have been taken only for the slow-frame counters
    if (t0 > 0) {
        D3DSURFACE_DESC d = {};
        self->GetDesc(&d);
        perfAdd(d.Usage & D3DUSAGE_RENDERTARGET ? "surface lock (render target: readback)" : d.Pool == D3DPOOL_DEFAULT ? "surface lock (default pool)" : "surface lock (system/managed)", perfNow() - t0);
    }
    return hr;
}
// An answered lock never reached the device, so neither does its unlock.
static HRESULT STDMETHODCALLTYPE h_SurfUnlock(IDirect3DSurface9* self) {
    if (g_rbLocked == self) { g_rbLocked = nullptr; return D3D_OK; }
    if (dupUnlock(self)) return D3D_OK;
    return surfLevelUnlock(self, o_SurfUnlock);
}
// DXVK's surfaces share one vtable (back buffer, render targets, texture levels, offscreen surfaces).
// So it is patched once, from the back buffer's: 13 LockRect, 14 UnlockRect.
static void readbackInstall(IDirect3DDevice9* dev) {
    if (o_SurfLock) return;
    IDirect3DSurface9* bb = 0;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    void** vt = *(void***)bb;
    o_SurfLock = (SurfLock_t)vt[13]; patch(&vt[13], (void*)h_SurfLock);
    o_SurfUnlock = (SurfUnlock_t)vt[14]; patch(&vt[14], (void*)h_SurfUnlock);
    bb->Release();
}
