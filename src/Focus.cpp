// Lets the controllers play while another window has the focus. The game takes its input from window messages, but asks
// Windows whether its window is active, where the desktop cursor is and which keys are down. While it is in the background
// we post the messages to its window and answer those questions for it, so the desktop mouse and keyboard stay free.
#include "Common.h"

namespace focus {
static POINT s_pos; static char s_down[256];             // cursor in the client area; key: 1 pressed through Windows, 2 by message
static bool s_aimed; static float s_aimX, s_aimY; static POINT s_drawn;   // where the controller points, exactly, and where the game draws its cursor
static bool Away() { return xr::active && d3d::window && (GetForegroundWindow() != d3d::window || IsIconic(d3d::window)); }
static decltype(&GetActiveWindow) oActive; static decltype(&GetCursorPos) oGetPos; static decltype(&SetCursorPos) oSetPos;
static decltype(&ClipCursor) oClip; static decltype(&GetAsyncKeyState) oAsync; static decltype(&GetKeyState) oKey;
static HWND  WINAPI hkActive() { return Away() ? d3d::window : oActive(); }
static BOOL  WINAPI hkGetPos(POINT* p) {
    if (Away()) { *p = s_pos; return ClientToScreen(d3d::window, p); }
    BOOL ok = oGetPos(p);
    if (ok && d3d::window) { s_pos = *p; ScreenToClient(d3d::window, &s_pos); }
    return ok;
}
static BOOL  WINAPI hkSetPos(int x, int y) { if (!Away()) return oSetPos(x, y); s_pos = { x, y }; return ScreenToClient(d3d::window, &s_pos); }
static BOOL  WINAPI hkClip(const RECT* r) { return Away() && r ? TRUE : oClip(r); }
static SHORT Held(int vk) { return vk > 0 && vk < 256 && s_down[vk] ? (SHORT)0x8000 : 0; }
static SHORT WINAPI hkAsync(int vk) { return Away() ? Held(vk) : oAsync(vk); }
static SHORT WINAPI hkKey(int vk) { return Away() ? Held(vk) : oKey(vk); }

// Replaces the function in the import table of the game only; drivers, overlays and this file keep the real one.
template <class T> static void Import(const char* name, T detour, T& orig) {
    auto* base = (BYTE*)GetModuleHandleA(nullptr); auto* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; d->Name; d++) {
        if (_stricmp((char*)base + d->Name, "user32.dll") || !d->OriginalFirstThunk) continue;
        auto *n = (IMAGE_THUNK_DATA*)(base + d->OriginalFirstThunk), *f = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; n->u1.AddressOfData; n++, f++) {
            if (IMAGE_SNAP_BY_ORDINAL(n->u1.Ordinal) || strcmp(((IMAGE_IMPORT_BY_NAME*)(base + n->u1.AddressOfData))->Name, name)) continue;
            DWORD old; if (!VirtualProtect(&f->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) return;
            orig = (T)f->u1.Function; f->u1.Function = (DWORD_PTR)detour; VirtualProtect(&f->u1.Function, sizeof(void*), old, &old);
            return;
        }
    }
    Log("Import %s not found", name);
}
void Install() {
    Import("GetActiveWindow", &hkActive, oActive); Import("GetCursorPos", &hkGetPos, oGetPos); Import("SetCursorPos", &hkSetPos, oSetPos);
    Import("ClipCursor", &hkClip, oClip); Import("GetAsyncKeyState", &hkAsync, oAsync); Import("GetKeyState", &hkKey, oKey);
}

static void Send(int vk, bool down) {                    // through Windows, to whichever window has the focus
    INPUT i{};
    if (vk == VK_LBUTTON) { i.type = INPUT_MOUSE; i.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; }
    else { i.type = INPUT_KEYBOARD; i.ki.wVk = (WORD)vk; i.ki.wScan = (WORD)MapVirtualKeyA(vk, MAPVK_VK_TO_VSC); i.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP; }
    SendInput(1, &i, sizeof i);
}
static void Post(int vk, bool down) {                    // straight to the game
    if (vk == VK_LBUTTON) PostMessageA(d3d::window, down ? WM_LBUTTONDOWN : WM_LBUTTONUP, down ? MK_LBUTTON : 0, MAKELPARAM(s_pos.x, s_pos.y));
    else PostMessageA(d3d::window, down ? WM_KEYDOWN : WM_KEYUP, vk, 1 | MapVirtualKeyA(vk, MAPVK_VK_TO_VSC) << 16 | (down ? 0 : 0xC0000000));
}
void Press(int vk, bool down) {                          // key or VK_LBUTTON; sends only on change
    if (vk <= 0 || vk > 255 || !s_down[vk] == !down) return;
    const bool post = down ? Away() : s_down[vk] == 2;
    s_down[vk] = down ? (post ? 2 : 1) : 0;
    post ? Post(vk, down) : Send(vk, down);
}
void Update() {
    s_aimed = false;
    if (!Away()) return;
    // What is held when the focus goes stays held for the game, but not for the window that has the focus now.
    for (int vk = 1; vk < 256; vk++) if (s_down[vk] == 1) { s_down[vk] = 2; Send(vk, false); }
}
void MoveCursor(float u, float v) {                      // 0-1 across the picture
    const RECT r = engine::Picture();
    s_aimX = r.left + u * (r.right - r.left); s_aimY = r.top + v * (r.bottom - r.top); s_aimed = true;
    POINT p{ std::min((LONG)s_aimX, r.right - 1), std::min((LONG)s_aimY, r.bottom - 1) };
    if (Away()) {
        s_pos = p; PostMessageA(d3d::window, WM_MOUSEMOVE, s_down[VK_LBUTTON] ? MK_LBUTTON : 0, MAKELPARAM(s_pos.x, s_pos.y)); return;
    }
    // The game re-evaluates what is under the cursor only on real mouse input, so SetCursorPos is not enough.
    if (!ClientToScreen(d3d::window, &p)) return;
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN), vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT i{}; i.type = INPUT_MOUSE; i.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    i.mi.dx = (LONG)(((p.x - vx) * 65536LL + 32768) / std::max(vw, 1)); i.mi.dy = (LONG)(((p.y - vy) * 65536LL + 32768) / std::max(vh, 1));
    SendInput(1, &i, sizeof i);
}
// The game draws its cursor where the last mouse message put it: on a whole pixel of a small window, a frame late.
bool CursorOffset(float& x, float& y) {                  // from there to where the controller points now, in pixels
    if (!s_aimed) return false;
    const RECT r = engine::Picture();                    // the game keeps its cursor inside
    x = s_aimX - std::clamp(s_drawn.x, r.left, r.right); y = s_aimY - std::clamp(s_drawn.y, r.top, r.bottom); return true;
}
void Cursor(float& x, float& y) {                        // where it is seen, in pixels
    if (s_aimed) { x = s_aimX; y = s_aimY; } else { x = (float)s_drawn.x; y = (float)s_drawn.y; }
}
bool Ignore(UINT m, LPARAM l) {
    if (m != WM_MOUSEMOVE) return false;
    // The desktop mouse passing over the game's window in the background must not move the game's cursor.
    if (Away() && l != MAKELPARAM(s_pos.x, s_pos.y)) return true;
    s_drawn = { (short)LOWORD(l), (short)HIWORD(l) }; return false;
}
}
