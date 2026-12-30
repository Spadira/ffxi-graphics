/**
 * Copyright (C) 2015 Patrick Mours. All rights reserved.
 * License: https://github.com/crosire/d3d8to9#license
 */

#include "d3d8to9.hpp"

Direct3DSurface8::Direct3DSurface8(Direct3DDevice8 *Device, IDirect3DSurface9 *ProxyInterface) :
	Device(Device), ProxyInterface(ProxyInterface)
{
	Device->ProxyAddressLookupTable->SaveAddress(this, ProxyInterface);
}
Direct3DSurface8::~Direct3DSurface8()
{
}

HRESULT STDMETHODCALLTYPE Direct3DSurface8::QueryInterface(REFIID riid, void **ppvObj)
{
	if (ppvObj == nullptr)
		return E_POINTER;

	if (riid == __uuidof(IDirect3DSurface8) ||
		riid == __uuidof(IUnknown))
	{
		AddRef();
		*ppvObj = static_cast<IDirect3DSurface8 *>(this);

		return S_OK;
	}

	const HRESULT hr = ProxyInterface->QueryInterface(ConvertREFIID(riid), ppvObj);
	if (SUCCEEDED(hr))
		GenericQueryInterface(riid, ppvObj, Device);

	return hr;
}
ULONG STDMETHODCALLTYPE Direct3DSurface8::AddRef()
{
	return ProxyInterface->AddRef();
}
ULONG STDMETHODCALLTYPE Direct3DSurface8::Release()
{
	return ProxyInterface->Release();
}

HRESULT STDMETHODCALLTYPE Direct3DSurface8::GetDevice(IDirect3DDevice8 **ppDevice)
{
	if (ppDevice == nullptr)
		return D3DERR_INVALIDCALL;

	Device->AddRef();

	*ppDevice = Device;

	return D3D_OK;
}
HRESULT STDMETHODCALLTYPE Direct3DSurface8::SetPrivateData(REFGUID refguid, const void *pData, DWORD SizeOfData, DWORD Flags)
{
	return ProxyInterface->SetPrivateData(refguid, pData, SizeOfData, Flags);
}
HRESULT STDMETHODCALLTYPE Direct3DSurface8::GetPrivateData(REFGUID refguid, void *pData, DWORD *pSizeOfData)
{
	return ProxyInterface->GetPrivateData(refguid, pData, pSizeOfData);
}
HRESULT STDMETHODCALLTYPE Direct3DSurface8::FreePrivateData(REFGUID refguid)
{
	return ProxyInterface->FreePrivateData(refguid);
}
HRESULT STDMETHODCALLTYPE Direct3DSurface8::GetContainer(REFIID riid, void **ppContainer)
{
	const HRESULT hr = ProxyInterface->GetContainer(ConvertREFIID(riid), ppContainer);
	if (SUCCEEDED(hr))
		GenericQueryInterface(riid, ppContainer, Device);

	return hr;
}
HRESULT STDMETHODCALLTYPE Direct3DSurface8::GetDesc(D3DSURFACE_DESC8 *pDesc)
{
	if (pDesc == nullptr)
		return D3DERR_INVALIDCALL;

	D3DSURFACE_DESC SurfaceDesc;

	const HRESULT hr = ProxyInterface->GetDesc(&SurfaceDesc);
	if (FAILED(hr))
		return hr;

	ConvertSurfaceDesc(SurfaceDesc, *pDesc);

	return D3D_OK;
}
#ifdef FFXI_CAMSHOT
extern "C" void fixclock_note(const char*); extern "C" unsigned fixclock_frames();  // remixd3d8 only (remixd3d8.cpp)
#endif
HRESULT STDMETHODCALLTYPE Direct3DSurface8::LockRect(D3DLOCKED_RECT *pLockedRect, const RECT *pRect, DWORD Flags)
{
#ifdef FFXI_CAMSHOT
	// remixd3d8: the first 400 reads (before frame 1100) of system-memory or render-target surfaces are logged with
	// a byte sum of their top-left corner, to see what the game reads back from the GPU and whether it got data
	{ D3DSURFACE_DESC d; ProxyInterface->GetDesc(&d);
	  if (d.Pool == D3DPOOL_SYSTEMMEM || (d.Usage & D3DUSAGE_RENDERTARGET)) {  // [readback log] what the game reads from GPU-written surfaces
	    const HRESULT hr = ProxyInterface->LockRect(pLockedRect, pRect, Flags);
	    static int n; if (SUCCEEDED(hr) && pLockedRect && n < 400 && fixclock_frames() < 1100) { n++; unsigned long long sum = 0; const unsigned char* q = (const unsigned char*)pLockedRect->pBits;
	      const UINT rows = pRect ? (UINT)(pRect->bottom - pRect->top) : d.Height, bytes = (pRect ? (UINT)(pRect->right - pRect->left) : d.Width) * 4;
	      for (UINT y = 0; y < rows && y < 64; y++) for (UINT x = 0; x < bytes && x < 256; x++) sum += q[(size_t)y * pLockedRect->Pitch + x];
	      char b[160]; sprintf_s(b, "readback LockRect %ux%u fmt %d pool %d usage %lx flags %lx sum %llu", d.Width, d.Height, (int)d.Format, (int)d.Pool, d.Usage, Flags, sum); fixclock_note(b); }
	    return hr; } }
#endif
	return ProxyInterface->LockRect(pLockedRect, pRect, Flags);  // the add-on's D3D9 surface hook times it and may answer it early
}
HRESULT STDMETHODCALLTYPE Direct3DSurface8::UnlockRect()
{
	return ProxyInterface->UnlockRect();
}
