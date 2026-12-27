// Direct3D 9 side: upgrades the game to D3D9Ex (needed to share render targets with D3D11
// without a CPU copy), sizes the back buffer for the headset and captures each eye.
#include "Common.h"
#include "MinHook.h"

namespace d3d {
IDirect3DDevice9Ex* device; HWND window; bool capturedThisPass; int captureEye = -1; uint32_t eyeW, eyeH;
static IDirect3DTexture9* s_tex[2]; static IDirect3DSurface9* s_surf[2]; static HANDLE s_shared[2];
static IDirect3DQuery9* s_query; static IDirect3DSwapChain9* s_mirror; static SIZE s_mirrorSize;

// D3D9Ex rejects D3DPOOL_MANAGED. Pool 6 is the runtime's own (undocumented) managed pool for
// Ex devices and supports the same Lock/evict behaviour that the engine and D3DX rely on.
static D3DPOOL FixPool(D3DPOOL p) { return p == D3DPOOL_MANAGED ? (D3DPOOL)6 : p; }

#define DEV IDirect3DDevice9*
using FnPresent = HRESULT(WINAPI*)(DEV, const RECT*, const RECT*, HWND, const RGNDATA*);
using FnReset   = HRESULT(WINAPI*)(DEV, D3DPRESENT_PARAMETERS*);
using FnTex     = HRESULT(WINAPI*)(DEV, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**, HANDLE*);
using FnVol     = HRESULT(WINAPI*)(DEV, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*);
using FnCube    = HRESULT(WINAPI*)(DEV, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9**, HANDLE*);
using FnVB      = HRESULT(WINAPI*)(DEV, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
using FnIB      = HRESULT(WINAPI*)(DEV, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*);
using FnCreate  = HRESULT(WINAPI*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
static FnPresent oPresent; static FnReset oReset; static FnTex oTex; static FnVol oVol; static FnCube oCube;
static FnVB oVB; static FnIB oIB; static FnCreate oCreate;

static HRESULT WINAPI hkTex(DEV d, UINT w, UINT h, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DTexture9** o, HANDLE* s) { return oTex(d, w, h, l, u, f, FixPool(p), o, s); }
static HRESULT WINAPI hkVol(DEV d, UINT w, UINT h, UINT z, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DVolumeTexture9** o, HANDLE* s) { return oVol(d, w, h, z, l, u, f, FixPool(p), o, s); }
static HRESULT WINAPI hkCube(DEV d, UINT e, UINT l, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DCubeTexture9** o, HANDLE* s) { return oCube(d, e, l, u, f, FixPool(p), o, s); }
static HRESULT WINAPI hkVB(DEV d, UINT n, DWORD u, DWORD f, D3DPOOL p, IDirect3DVertexBuffer9** o, HANDLE* s) { return oVB(d, n, u, f, FixPool(p), o, s); }
static HRESULT WINAPI hkIB(DEV d, UINT n, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DIndexBuffer9** o, HANDLE* s) { return oIB(d, n, u, f, FixPool(p), o, s); }

// D3DX refuses managed resources as soon as it can see an Ex device, so keep that interface private.
using FnQI = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);
static FnQI oDevQI;
static HRESULT WINAPI hkDevQI(IUnknown* d, REFIID iid, void** out) {
    if (IsEqualGUID(iid, __uuidof(IDirect3DDevice9Ex)) && out) { *out = nullptr; return E_NOINTERFACE; }
    return oDevQI(d, iid, out);
}

template <class T> static void Release(T*& p) { if (p) { p->Release(); p = nullptr; } }

static bool CreateEyeTargets() {
    if (s_surf[1]) return true;
    for (int i = 0; i < 2; i++) {
        s_shared[i] = nullptr;
        HRESULT h = device->CreateTexture(eyeW, eyeH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_tex[i], &s_shared[i]);
        if (FAILED(h)) { Log("Shared eye texture failed: %08lX", h); return false; }
        s_tex[i]->GetSurfaceLevel(0, &s_surf[i]);
    }
    device->CreateQuery(D3DQUERYTYPE_EVENT, &s_query);
    return true;
}
HANDLE SharedEyeHandle(int eye) { return s_shared[eye]; }
SIZE ClientSize() {                                      // a minimised window has none: then the last one
    static SIZE last; RECT rc; if (GetClientRect(window, &rc) && rc.right > 0 && rc.bottom > 0) last = { rc.right, rc.bottom };
    return last;
}

// The viewer stands in a large black box whose front has a hole.
struct MaskVertex { float x, y, z; };
static MaskVertex s_mask[54]; static Mat4 s_maskClip; static bool s_masked;
bool DrawingShadows() {                                 // into a square texture
    IDirect3DSurface9* rt = nullptr; D3DSURFACE_DESC d{};
    if (!device || FAILED(device->GetRenderTarget(0, &rt)) || !rt) return false;
    rt->GetDesc(&d); rt->Release();
    return d.Width == d.Height && !(d.Width & (d.Width - 1)) && d.Width != eyeW;
}

void MaskOff() { s_masked = false; }
void MaskAround(const Mat4& toClip, float w, float h, float d) {
    const float B = 100; int n = 0; d = -d;
    auto quad = [&](MaskVertex a, MaskVertex b, MaskVertex c, MaskVertex e) { for (auto& v : { a, b, c, a, c, e }) s_mask[n++] = v; };
    const MaskVertex in[4]{ { -w, -h, d }, { w, -h, d }, { w, h, d }, { -w, h, d } }, front[4]{ { -B, -B, d }, { B, -B, d }, { B, B, d }, { -B, B, d } }, back[4]{ { -B, -B, B }, { B, -B, B }, { B, B, B }, { -B, B, B } };
    for (int i = 0; i < 4; i++) { int j = (i + 1) % 4; quad(front[i], front[j], in[j], in[i]); quad(front[i], front[j], back[j], back[i]); }
    quad(back[0], back[1], back[2], back[3]);
    s_maskClip = toClip; s_masked = true;
}
// Plain untextured drawing. The engine relies on its cached device state, so s_state must be applied afterwards.
static IDirect3DStateBlock9* s_state;
static bool PlainState() {
    if (!s_state && FAILED(device->CreateStateBlock(D3DSBT_ALL, &s_state))) return false;
    s_state->Capture();
    device->SetVertexShader(nullptr); device->SetPixelShader(nullptr); device->SetTexture(0, nullptr);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1); device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1); device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE); device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    const DWORD rs[][2]{ { D3DRS_TEXTUREFACTOR, 0xFF000000 }, { D3DRS_LIGHTING, FALSE }, { D3DRS_FOGENABLE, FALSE }, { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_FILLMODE, D3DFILL_SOLID },
        { D3DRS_ZENABLE, FALSE }, { D3DRS_STENCILENABLE, FALSE }, { D3DRS_ALPHABLENDENABLE, FALSE }, { D3DRS_ALPHATESTENABLE, FALSE }, { D3DRS_SCISSORTESTENABLE, FALSE },
        { D3DRS_CLIPPING, TRUE }, { D3DRS_CLIPPLANEENABLE, 0 }, { D3DRS_COLORWRITEENABLE, 0xF }, { D3DRS_SRGBWRITEENABLE, FALSE } };
    for (auto& r : rs) device->SetRenderState((D3DRENDERSTATETYPE)r[0], r[1]);
    return true;
}
static void DrawMask(IDirect3DSurface9* target) {
    if (!PlainState()) return;
    IDirect3DSurface9 *rt = nullptr, *depth = nullptr; device->GetRenderTarget(0, &rt); device->GetDepthStencilSurface(&depth);
    device->SetDepthStencilSurface(nullptr); device->SetRenderTarget(0, target);
    const Mat4 id = Mat4::Identity();
    device->SetTransform(D3DTS_WORLD, (const D3DMATRIX*)&id); device->SetTransform(D3DTS_VIEW, (const D3DMATRIX*)&id); device->SetTransform(D3DTS_PROJECTION, (const D3DMATRIX*)&s_maskClip);
    device->SetFVF(D3DFVF_XYZ);
    if (SUCCEEDED(device->BeginScene())) { device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, _countof(s_mask) / 3, s_mask, sizeof s_mask[0]); device->EndScene(); }
    device->SetRenderTarget(0, rt); device->SetDepthStencilSurface(depth);
    s_state->Apply();
    Release(rt); Release(depth);
}

// The depth buffer is multisampled and cannot be read, but the GPU can count how much of a small square passes the depth
// test. The answers are ready by the end of the frame, when we have to wait for the GPU anyway.
static IDirect3DQuery9* s_probe[PROBES + 1]; static Vec3 s_probeAt[PROBES]; static int s_probeOnTop, s_clears[2]; static bool s_probeSet, s_probeDone;
void ProbeDepth(const Vec3* points, int scenesOnTop) { memcpy(s_probeAt, points, sizeof s_probeAt); s_probeOnTop = scenesOnTop; s_probeSet = true; }
static void DrawProbes() {
    s_probeSet = false;
    for (auto& q : s_probe) if (!q && FAILED(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &q))) return;
    if (!PlainState()) return;
    const D3DVIEWPORT9 full{ 0, 0, eyeW, eyeH, 0, 1 }; device->SetViewport(&full);
    device->SetFVF(D3DFVF_XYZRHW); device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    device->SetRenderState(D3DRS_ZENABLE, TRUE); device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    const bool begun = SUCCEEDED(device->BeginScene());
    for (int i = 0; i <= PROBES; i++) {                  // the last one always passes: the size of a square
        const Vec3 p = i < PROBES ? s_probeAt[i] : Vec3{ eyeW * 0.5f, eyeH * 0.5f, 0.5f }; const float r = 2;
        const float v[4][4]{ { p.x - r, p.y - r, p.z, 1 }, { p.x + r, p.y - r, p.z, 1 }, { p.x - r, p.y + r, p.z, 1 }, { p.x + r, p.y + r, p.z, 1 } };
        device->SetRenderState(D3DRS_ZFUNC, i < PROBES ? D3DCMP_LESSEQUAL : D3DCMP_ALWAYS);
        s_probe[i]->Issue(D3DISSUE_BEGIN); device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]); s_probe[i]->Issue(D3DISSUE_END);
    }
    if (begun) device->EndScene();
    s_state->Apply(); s_probeDone = true;
}
// The engine clears the depth before each scene, and sometimes in between for its effects. Both eyes are drawn by the same
// steps, so the first eye tells which one completes the 3D scene: of those before the scenes on top, that with the most drawing.
static int s_drawn, s_steps[64];
using FnDraw = HRESULT(WINAPI*)(DEV, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT); static FnDraw oDraw;
static HRESULT WINAPI hkDraw(DEV d, D3DPRIMITIVETYPE t, INT base, UINT min, UINT n, UINT start, UINT count) { s_drawn++; return oDraw(d, t, base, min, n, start, count); }
static void CountClear() {                               // also at the end of the picture
    int& n = s_clears[captureEye];
    if (captureEye == 0 && n < 64) s_steps[n] = s_drawn;
    if (captureEye == 1 && s_probeSet) {
        const int last = std::min(s_clears[0], 64) - 1 - s_probeOnTop;
        if (last >= 0 && n == std::max_element(s_steps, s_steps + last + 1) - s_steps) DrawProbes();
    }
    n++; s_drawn = 0;
}
bool ProbeRead(bool* hidden) {
    const bool done = s_probeDone; s_probeDone = s_probeSet = false; s_clears[0] = s_clears[1] = s_drawn = 0;
    DWORD all, n; if (!done || s_probe[PROBES]->GetData(&all, sizeof all, D3DGETDATA_FLUSH) != S_OK || !all) return false;
    for (int i = 0; i < PROBES; i++) { if (s_probe[i]->GetData(&n, sizeof n, 0) != S_OK) return false; hidden[i] = n * 2 < all; }
    return true;
}

static void CaptureBackBuffer(int eye) {
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    HRESULT h = device->StretchRect(bb, nullptr, s_surf[eye], nullptr, D3DTEXF_NONE);
    bb->Release();
    if (FAILED(h)) { static bool once; if (!once) Log("Eye capture failed: %08lX", h); once = true; return; }
    if (s_masked) DrawMask(s_surf[eye]);
    capturedThisPass = true;
}

// Shared surfaces carry no implicit synchronisation, so D3D9 must be finished before D3D11 reads.
void FinishGpuWork() {
    if (!s_query) return;
    s_query->Issue(D3DISSUE_END);
    DWORD start = GetTickCount();
    while (s_query->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_FALSE && GetTickCount() - start < 250) SwitchToThread();
}

void UpdateMirror(bool crop) {
    RECT rc; if (!GetClientRect(window, &rc) || rc.right < 8 || rc.bottom < 8) return;
    if (!s_mirror || s_mirrorSize.cx != rc.right || s_mirrorSize.cy != rc.bottom) {
        Release(s_mirror);
        D3DPRESENT_PARAMETERS pp{};
        pp.BackBufferWidth = rc.right; pp.BackBufferHeight = rc.bottom; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.Windowed = TRUE; pp.hDeviceWindow = window;
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        if (FAILED(device->CreateAdditionalSwapChain(&pp, &s_mirror))) return;
        s_mirrorSize = { rc.right, rc.bottom };
    }
    RECT src{ 0, 0, (LONG)eyeW, (LONG)eyeH };
    if (crop) {                                         // keep the window's aspect ratio
        float win = (float)rc.right / rc.bottom, img = (float)eyeW / eyeH;
        if (win > img) { LONG h = (LONG)(eyeW / win); src.top = (eyeH - h) / 2; src.bottom = src.top + h; }
        else           { LONG w = (LONG)(eyeH * win); src.left = (eyeW - w) / 2; src.right = src.left + w; }
    }
    IDirect3DSurface9* bb = nullptr;
    if (SUCCEEDED(s_mirror->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
        device->StretchRect(s_surf[0], &src, bb, nullptr, D3DTEXF_LINEAR);
        bb->Release();
        s_mirror->Present(nullptr, nullptr, nullptr, nullptr, 0);
    }
}

// The engine clears through a viewport of its configured resolution, which need not match its window either.
// Widen that to the whole eye, or the depth of the scene remains and hides menus and the inventory.
using FnClear = HRESULT(WINAPI*)(DEV, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);
static FnClear oClear;
static HRESULT WINAPI hkClear(DEV d, DWORD n, const D3DRECT* r, DWORD flags, D3DCOLOR c, float z, DWORD st) {
    D3DVIEWPORT9 vp;
    if (captureEye >= 0 && d == device && !n && flags & D3DCLEAR_ZBUFFER) {
        IDirect3DSurface9 *rt = nullptr, *bb = nullptr; d->GetRenderTarget(0, &rt); d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        if (rt && rt == bb) CountClear();
        Release(rt); Release(bb);
    }
    if (xr::active && d == device && !n && SUCCEEDED(d->GetViewport(&vp)) && vp.X == 0 && vp.Y == 0 && (vp.Width != eyeW || vp.Height != eyeH)) {
        IDirect3DSurface9* rt = nullptr; D3DSURFACE_DESC desc{};
        if (SUCCEEDED(d->GetRenderTarget(0, &rt))) { rt->GetDesc(&desc); rt->Release(); }
        if (desc.Width == eyeW && desc.Height == eyeH) {
            D3DVIEWPORT9 full{ 0, 0, eyeW, eyeH, 0, 1 };
            d->SetViewport(&full); HRESULT h = oClear(d, n, r, flags, c, z, st); d->SetViewport(&vp);
            return h;
        }
    }
    return oClear(d, n, r, flags, c, z, st);
}

static HRESULT WINAPI hkPresent(DEV d, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    if (!xr::active || d != device || !s_surf[1]) return oPresent(d, a, b, w, r);
    if (captureEye >= 0) { CountClear(); CaptureBackBuffer(captureEye); return D3D_OK; }   // mirrored after both eyes
    // Anything outside the main render loop (splash, loading) or while the headset is idle.
    CaptureBackBuffer(0);
    UpdateMirror(false);
    xr::SubmitFlat();
    return D3D_OK;
}

static void FixParams(D3DPRESENT_PARAMETERS* pp) {
    Log("Game asked for %ux%u windowed=%d msaa=%d", pp->BackBufferWidth, pp->BackBufferHeight, pp->Windowed, pp->MultiSampleType);
    if (!xr::active) return;
    pp->BackBufferWidth = eyeW; pp->BackBufferHeight = eyeH;
    pp->Windowed = TRUE; pp->FullScreen_RefreshRateInHz = 0;
    if (pp->BackBufferFormat == D3DFMT_R5G6B5 || pp->BackBufferFormat == D3DFMT_X1R5G5B5) pp->BackBufferFormat = D3DFMT_X8R8G8B8;
    pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;   // the headset paces the game
}

static HRESULT WINAPI hkReset(DEV d, D3DPRESENT_PARAMETERS* pp) {
    if (d == device) { FixParams(pp); Release(s_mirror); Release(s_state); }
    HRESULT h = oReset(d, pp);
    Log("Device reset: %08lX", h);
    if (SUCCEEDED(h) && d == device && xr::active) engine::SetResolution(eyeW, eyeH);
    return h;
}

template <class T> static void Hook(void* obj, int slot, T detour, T* orig) {
    void* target = (*(void***)obj)[slot];
    if (MH_CreateHook(target, (void*)detour, (void**)orig) != MH_OK || MH_EnableHook(target) != MH_OK) Log("D3D9 hook %d failed", slot);
}

// The game stops completely when its window loses focus, which would freeze the picture in the headset.
static WNDPROC s_wndProc;
static LRESULT CALLBACK VrWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    bool uni = IsWindowUnicode(h) != 0;
    if (xr::active && ((m == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE) || (m == WM_ACTIVATEAPP && !w)))
        return uni ? DefWindowProcW(h, m, w, l) : DefWindowProcA(h, m, w, l);
    // The game hides its cursor when the desktop mouse leaves the window and shows it again on the next move.
    // With a controller steering the mouse that makes the cursor flicker.
    if (xr::active && m == WM_MOUSELEAVE) return 0;
    if (focus::Ignore(m, l)) return 0;
    return uni ? CallWindowProcW(s_wndProc, h, m, w, l) : CallWindowProcA(s_wndProc, h, m, w, l);
}

static HRESULT WINAPI hkCreateDevice(IDirect3D9* self, UINT ad, D3DDEVTYPE t, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    IDirect3D9Ex* ex = nullptr;
    if (FAILED(self->QueryInterface(__uuidof(IDirect3D9Ex), (void**)&ex))) return oCreate(self, ad, t, focus, flags, pp, out);
    if (xr::active) xr::EyeSize(eyeW, eyeH);
    FixParams(pp);
    D3DDISPLAYMODEEX mode{ sizeof mode, pp->BackBufferWidth, pp->BackBufferHeight, pp->FullScreen_RefreshRateInHz, pp->BackBufferFormat, D3DSCANLINEORDERING_PROGRESSIVE };
    IDirect3DDevice9Ex* dev = nullptr;
    HRESULT h = ex->CreateDeviceEx(ad, t, focus, flags, pp, pp->Windowed ? nullptr : &mode, &dev);
    ex->Release();
    Log("CreateDeviceEx %ux%u: %08lX", pp->BackBufferWidth, pp->BackBufferHeight, h);
    if (FAILED(h)) return h;
    *out = dev;
    if (device) return h;
    device = dev; window = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
    if (!s_wndProc) s_wndProc = (WNDPROC)(IsWindowUnicode(window) ? SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)VrWndProc) : SetWindowLongPtrA(window, GWLP_WNDPROC, (LONG_PTR)VrWndProc));
    Hook(dev, 0, &hkDevQI, &oDevQI);
    Hook(dev, 16, &hkReset, &oReset);     Hook(dev, 17, &hkPresent, &oPresent);
    Hook(dev, 23, &hkTex, &oTex);         Hook(dev, 24, &hkVol, &oVol);   Hook(dev, 25, &hkCube, &oCube);
    Hook(dev, 26, &hkVB, &oVB);           Hook(dev, 27, &hkIB, &oIB);     Hook(dev, 43, &hkClear, &oClear);
    Hook(dev, 82, &hkDraw, &oDraw);
    dev->SetMaximumFrameLatency(1);
    if (xr::active) {
        engine::SetResolution(eyeW, eyeH);
        if (!CreateEyeTargets() || !xr::AttachDevice()) { Log("VR output unavailable - running without a headset"); xr::active = false; }
    }
    return h;
}

IDirect3D9* CreateD3D9(UINT sdk) {
    char p[MAX_PATH]; GetSystemDirectoryA(p, MAX_PATH); strcat_s(p, "\\d3d9.dll");
    HMODULE m = LoadLibraryA(p);
    auto ex = (HRESULT(WINAPI*)(UINT, IDirect3D9Ex**))GetProcAddress(m, "Direct3DCreate9Ex");
    auto plain = (IDirect3D9 * (WINAPI*)(UINT))GetProcAddress(m, "Direct3DCreate9");
    if (!g_cfg.enabled) return plain(sdk);
    IDirect3D9Ex* o = nullptr;
    if (!ex || FAILED(ex(sdk, &o))) { Log("D3D9Ex unavailable"); return plain(sdk); }
    if (engine::Install()) xr::active = xr::Init();
    if (!xr::active) { o->Release(); Log("VR inactive - the game runs normally"); return plain(sdk); }
    if (!oCreate) { Hook(o, 16, &hkCreateDevice, &oCreate); focus::Install(); }
    return o;
}

static void SaveBmp(const char* path, IDirect3DSurface9* s) {
    IDirect3DSurface9* sys = nullptr; D3DLOCKED_RECT r;
    if (FAILED(device->CreateOffscreenPlainSurface(eyeW, eyeH, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr))) return;
    FILE* f = nullptr;
    if (SUCCEEDED(device->GetRenderTargetData(s, sys)) && SUCCEEDED(sys->LockRect(&r, nullptr, D3DLOCK_READONLY))) {
        if (!fopen_s(&f, path, "wb") && f) {
            BITMAPFILEHEADER fh{ 0x4D42, 54 + eyeW * eyeH * 4, 0, 0, 54 };
            BITMAPINFOHEADER ih{ 40, (LONG)eyeW, -(LONG)eyeH, 1, 32 };
            fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
            for (uint32_t y = 0; y < eyeH; y++) fwrite((char*)r.pBits + y * r.Pitch, 4, eyeW, f);
            fclose(f);
        }
        sys->UnlockRect();
    }
    sys->Release();
}
void DumpEyes() {
    SaveBmp((g_dir + "TomiVR_left.bmp").c_str(), s_surf[0]);
    SaveBmp((g_dir + "TomiVR_right.bmp").c_str(), s_surf[1]);
}
}
