// The dxgi.dll proxy. Single source of truth for every export: this list drives
// the thunks, the function-pointer slots they jump through and the resolve table.
//
// It is the union of the real dxgi.dll export tables of every Windows 10-family
// build that matters, so that our DLL exports exactly the names the system's
// does and nothing the game or a system DLL could import goes missing:
//
//   Windows 10 19041.3636 (22H2)   19 names
//   Windows 11 26100.7920 (24H2)   + DXGIDisableVBlankVirtualization
//   Windows 10 10130 (early build) + DXGIRevertToSxS, DXGID3D10ETWRundown
//
// Sources: winexports.info / github.com/learn-more/winexports (dataset files
// data/exports/nt100_x64_19041 and nt100_x64_26200) and NirSoft's Windows 10
// DLL report for build 10130; cross-checked 2026-12-10.
//
// Deliberately NOT included: the 34 D3DKMT* names and OpenAdapter10* that only
// Vista/7/8.1 exported. Windows 10+ does not have them, so nothing running on a
// supported system can import them, and exporting them would make
// GetProcAddress succeed where vanilla Windows fails.
//
// Under Proton/Wine the system dxgi.dll (DXVK's) implements only a subset of
// these; the rest are bound to a stub returning E_NOTIMPL and reported in the log.
#define HT_DXGI_EXPORTS(X)                 \
    X(ApplyCompatResolutionQuirking)       \
    X(CompatString)                        \
    X(CompatValue)                         \
    X(DXGIDumpJournal)                     \
    X(PIXBeginCapture)                     \
    X(PIXEndCapture)                       \
    X(PIXGetCaptureState)                  \
    X(SetAppCompatStringPointer)           \
    X(UpdateHMDEmulationStatus)            \
    X(CreateDXGIFactory)                   \
    X(CreateDXGIFactory1)                  \
    X(CreateDXGIFactory2)                  \
    X(DXGID3D10CreateDevice)               \
    X(DXGID3D10CreateLayeredDevice)        \
    X(DXGID3D10GetLayeredDeviceSize)       \
    X(DXGID3D10RegisterLayers)             \
    X(DXGIDeclareAdapterRemovalSupport)    \
    X(DXGIDisableVBlankVirtualization)     \
    X(DXGIGetDebugInterface1)              \
    X(DXGIReportAdapterConfiguration)      \
    X(DXGID3D10ETWRundown)                 \
    X(DXGIRevertToSxS)
