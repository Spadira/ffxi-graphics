// Standalone d3d9.dll only (d3d9bias.cpp includes this when FFXICHAIN_MERGED is not defined): every d3d9.dll export
// the add-on doesn't implement itself is forwarded to the real D3D9 beside it, renamed real_d3d9.dll (DXVK or
// dgVoodoo), so a caller that looks one up still finds it. The merged d3d8.dll needs none of these.
#pragma comment(linker, "/export:D3DPERF_BeginEvent=real_d3d9.D3DPERF_BeginEvent")
#pragma comment(linker, "/export:D3DPERF_EndEvent=real_d3d9.D3DPERF_EndEvent")
#pragma comment(linker, "/export:D3DPERF_GetStatus=real_d3d9.D3DPERF_GetStatus")
#pragma comment(linker, "/export:D3DPERF_QueryRepeatFrame=real_d3d9.D3DPERF_QueryRepeatFrame")
#pragma comment(linker, "/export:D3DPERF_SetMarker=real_d3d9.D3DPERF_SetMarker")
#pragma comment(linker, "/export:D3DPERF_SetOptions=real_d3d9.D3DPERF_SetOptions")
#pragma comment(linker, "/export:D3DPERF_SetRegion=real_d3d9.D3DPERF_SetRegion")
#pragma comment(linker, "/export:DebugSetLevel=real_d3d9.DebugSetLevel")
#pragma comment(linker, "/export:DebugSetMute=real_d3d9.DebugSetMute")
#pragma comment(linker, "/export:Direct3D9EnableMaximizedWindowedModeShim=real_d3d9.Direct3D9EnableMaximizedWindowedModeShim")
#pragma comment(linker, "/export:Direct3DCreate9Ex=real_d3d9.Direct3DCreate9Ex")
#pragma comment(linker, "/export:Direct3DCreate9On12=real_d3d9.Direct3DCreate9On12")
#pragma comment(linker, "/export:Direct3DCreate9On12Ex=real_d3d9.Direct3DCreate9On12Ex")
#pragma comment(linker, "/export:Direct3DShaderValidatorCreate9=real_d3d9.Direct3DShaderValidatorCreate9")
#pragma comment(linker, "/export:PSGPError=real_d3d9.PSGPError")
#pragma comment(linker, "/export:PSGPSampleTexture=real_d3d9.PSGPSampleTexture")
