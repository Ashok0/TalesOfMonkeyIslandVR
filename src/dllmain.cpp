// Proxy entry points: the game loads this file as d3d9.dll.
#include "Common.h"
#include "MinHook.h"

static FARPROC Real(const char* name) {
    static HMODULE m; if (!m) { char p[MAX_PATH]; GetSystemDirectoryA(p, MAX_PATH); strcat_s(p, "\\d3d9.dll"); m = LoadLibraryA(p); }
    return GetProcAddress(m, name);
}
extern "C" {
IDirect3D9* WINAPI px_Create9(UINT sdk) {
    static bool once; if (!once) { once = true; ConfigLoad(); MH_Initialize(); Log("TomiVR loaded, simulate=%d", g_cfg.simulate); }
    return d3d::CreateD3D9(sdk);
}
HRESULT WINAPI px_Create9Ex(UINT sdk, IDirect3D9Ex** o) { return ((HRESULT(WINAPI*)(UINT, IDirect3D9Ex**))Real("Direct3DCreate9Ex"))(sdk, o); }
void*   WINAPI px_ShaderValidator() { return ((void* (WINAPI*)())Real("Direct3DShaderValidatorCreate9"))(); }
int     WINAPI px_BeginEvent(D3DCOLOR c, LPCWSTR n) { return ((int(WINAPI*)(D3DCOLOR, LPCWSTR))Real("D3DPERF_BeginEvent"))(c, n); }
int     WINAPI px_EndEvent() { return ((int(WINAPI*)())Real("D3DPERF_EndEvent"))(); }
DWORD   WINAPI px_GetStatus() { return ((DWORD(WINAPI*)())Real("D3DPERF_GetStatus"))(); }
void    WINAPI px_SetOptions(DWORD o) { ((void(WINAPI*)(DWORD))Real("D3DPERF_SetOptions"))(o); }
void    WINAPI px_SetMarker(D3DCOLOR c, LPCWSTR n) { ((void(WINAPI*)(D3DCOLOR, LPCWSTR))Real("D3DPERF_SetMarker"))(c, n); }
void    WINAPI px_SetRegion(D3DCOLOR c, LPCWSTR n) { ((void(WINAPI*)(D3DCOLOR, LPCWSTR))Real("D3DPERF_SetRegion"))(c, n); }
BOOL    WINAPI px_QueryRepeat() { return ((BOOL(WINAPI*)())Real("D3DPERF_QueryRepeatFrame"))(); }
}
// GOG Galaxy's overlay takes whichever module is called d3d9.dll and scans a fixed 0x128000 bytes of it
// for Microsoft's device vtable. A smaller DLL is read past its end, which crashes the game. This zeroed
// block makes our image larger than that (memory only, not file size); the overlay then finds no match and stays off.
static volatile char s_imagePadding[4 * 1024 * 1024];

// Records the location of faults and process exit in TomiVR.log.
static LONG CALLBACK FaultLogger(EXCEPTION_POINTERS* x) {
    static int n; auto* r = x->ExceptionRecord;
    if ((r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION || r->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO || r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) && n < 8) {
        n++; HMODULE m = nullptr; char name[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (char*)r->ExceptionAddress, &m); if (m) GetModuleFileNameA(m, name, MAX_PATH);
        Log("Fault %08lX at %p (%s+%lX) accessing %p", r->ExceptionCode, r->ExceptionAddress, strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name, (DWORD)((char*)r->ExceptionAddress - (char*)m), (void*)(r->NumberParameters > 1 ? r->ExceptionInformation[1] : 0));
        DWORD* sp = (DWORD*)x->ContextRecord->Esp; char line[400]; int len = 0;      // likely return addresses
        if (r->ExceptionCode != EXCEPTION_STACK_OVERFLOW) { for (int i = 0; i < 400 && len < 360 && !IsBadReadPtr(sp + i, 4); i++) if (sp[i] >= 0x401000 && sp[i] < 0x833000 && *(BYTE*)(sp[i] - 5) == 0xE8) len += sprintf_s(line + len, sizeof line - len, " %lX", sp[i]); if (len) Log("  stack:%s", line); }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) { (void)s_imagePadding[0]; DisableThreadLibraryCalls(h); LogInit(h); AddVectoredExceptionHandler(0, FaultLogger); }
    if (why == DLL_PROCESS_DETACH) Log("Process exit");
    return TRUE;
}
