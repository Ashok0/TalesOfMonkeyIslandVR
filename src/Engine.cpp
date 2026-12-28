// Telltale engine side. Functions are located by byte signature, so one DLL serves all five
// episodes. The engine renders a whole frame in RenderFrame(); we call it once per eye with
// the cameras' matrices replaced, then restore them so game logic and picking are unaffected.
#include "Common.h"
#include "MinHook.h"

namespace engine {
Mat4 uiFrame = Mat4::Identity(); float uiHalfW = 1.6f, uiHalfH = 0.9f;

// ---- structure offsets (identical in episodes 1-5) ----
enum : int {
    CAM_VIEW = 0x24, CAM_PROJ = 0x64, CAM_NEAR = 0xB0, CAM_FAR = 0xB4, CAM_FRUSTUM = 0x190, // 5 planes, world space
    CAM_DOF = 0x240,                                     // mbDOFEnabled
    SCENE_NEXT = 0x0C, SCENE_HIDDEN = 0x25, SCENE_NAME = 0x2C, SCENE_FULLFX = 0x260
};
template <class T> static T& At(void* p, int off) { return *(T*)((char*)p + off); }

using FnRenderFrame = bool(__cdecl*)();
using FnCam = void(__fastcall*)(void* cam, void*);
using FnSceneCam = void**(__fastcall*)(void* scene, void*, void** out);
static FnRenderFrame oRenderFrame; static FnCam oUpdateView, oUpdateProj; static FnSceneCam getSceneCamera;
static void** s_sceneList; static uint32_t *s_width, *s_height;

struct Override { void* cam; Mat4 view, proj; float planes[5][4]; Mat4 savedView, savedProj; float savedPlanes[5][4]; bool ui, menu, fixed, savedDof; Mat4 anchor; };   // anchor: tracking space (game units) -> this scene's world
static std::vector<Override> s_over;
static bool s_applying;
static float s_diorama;                                  // game units per metre behind the window, 0 = the world surrounds the viewer
static float s_dioramaZoom;                              // these shots use a long lens: enlarges their picture

static uint8_t* Find(const char* name, const char* sig) {
    static uint8_t* base = (uint8_t*)GetModuleHandleA(nullptr);
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    std::vector<int> pat;
    for (const char* p = sig; *p;) { if (*p == ' ') { p++; continue; } if (*p == '?') { pat.push_back(-1); p += 2; } else { pat.push_back(strtol(p, (char**)&p, 16)); } }
    uint8_t *b = base + sec->VirtualAddress, *e = b + sec->Misc.VirtualSize - pat.size(), *hit = nullptr; int n = 0;
    for (; b < e; b++) {
        size_t i = 0; while (i < pat.size() && (pat[i] < 0 || pat[i] == b[i])) i++;
        if (i == pat.size()) { hit = b; n++; }
    }
    Log("%-15s %p (%d match%s)", name, hit, n, n == 1 ? "" : "es");
    return n == 1 ? hit : nullptr;
}

static void Apply(const Override& o) {
    At<Mat4>(o.cam, CAM_VIEW) = o.view; At<Mat4>(o.cam, CAM_PROJ) = o.proj;
    if (!o.ui) {
        memcpy(&At<float>(o.cam, CAM_FRUSTUM), o.planes, sizeof o.planes);
        if (!g_cfg.depthOfField) At<bool>(o.cam, CAM_DOF) = false;
    }
}
// The engine refreshes camera matrices lazily, so re-assert ours whenever it does.
static void __fastcall hkUpdateView(void* cam, void* x) { oUpdateView(cam, x); if (s_applying) for (auto& o : s_over) if (o.cam == cam) Apply(o); }
static void __fastcall hkUpdateProj(void* cam, void* x) { oUpdateProj(cam, x); if (s_applying) for (auto& o : s_over) if (o.cam == cam) Apply(o); }

static const char* SceneName(void* scene) {              // engine string: buffer/pointer +0, size +0x10, capacity +0x14
    char* s = (char*)scene + SCENE_NAME;
    return *(uint32_t*)(s + 0x14) >= 16 ? *(const char**)s : s;
}

static bool IsUiScene(void* scene) { return _strnicmp(SceneName(scene), "ui_", 3) == 0; }

// The logos that open episode 1 float on a sea that exists only where the camera points. These shots are
// filmed from afar: they cut off the first 18 units, everything else in this scene starts at the lens.
static bool IsDioramaShot(void* scene, void* cam) { return _stricmp(SceneName(scene), "adv_ocean_demo.scene") == 0 && At<float>(cam, CAM_NEAR) > 5; }

// Fades and tints: these keep their own camera so that they cover the whole eye.
static bool IsOverlayScene(void* scene) { return _strnicmp(SceneName(scene), "fx_", 3) == 0; }

// Text and 2D sprites are drawn in window pixels through temporary orthographic cameras.
// Hand out copies whose projection continues onto the UI plane. (Copies, because the engine
// caches these cameras by matrix and ours change with every head movement.)
using FnScreenCam = void*(__cdecl*)(const Mat4* proj);
static FnScreenCam oScreenCam; static Mat4 s_clipToUi, s_clipToText, s_clipToCursor, s_clipToView, s_clipToName[2]; static bool s_menuOpen;
enum { CAM_SIZE = 0x248, SCREEN_CAMS = 1024 };
static uint8_t s_screenCams[SCREEN_CAMS][CAM_SIZE]; static void* s_screenSrc[SCREEN_CAMS]; static int s_screenCamCount;
static void* __cdecl hkScreenCam(const Mat4* proj) {
    void* cam = oScreenCam(proj);
    // Full-screen effects use a 0..1 space and must keep covering the whole eye.
    if (!s_applying || !cam || fabsf(proj->m[0][0]) > 0.1f) return cam;
    // One copy per original and eye: the engine batches and caches state by camera address.
    int n = 0; while (n < s_screenCamCount && s_screenSrc[n] != cam) n++;
    if (n < s_screenCamCount) return s_screenCams[n];
    if (n == SCREEN_CAMS) return cam;
    s_screenSrc[n] = cam; s_screenCamCount++;
    uint8_t* copy = s_screenCams[n];
    memcpy(copy, cam, CAM_SIZE);
    // The black card that dims the game behind the menu is the only thing drawn there on a virtual screen of 600 lines:
    // text has 1080, the cursor those of the window. Should these be 600 too, its depth offset is still -0, not 0.
    bool dimmer = s_menuOpen && fabsf(proj->m[1][1] * 600 - 2) < 1e-3f && !std::signbit(proj->m[3][2]);
    bool fade = fabsf(proj->m[1][1] * 1084 - 2) < 1e-3f && proj->m[2][2] < 0.5f;       // marked by the script; text has a depth range of 100
    int name = -1; for (int h = 0; h < 2; h++) if (fabsf(proj->m[1][1] * (1088 + 4 * h) - 2) < 1e-3f && proj->m[2][2] < 0.5f) name = h;   // likewise: what a hand touches
    Mat4 m = *proj * (name >= 0 ? s_clipToName[name] : dimmer || fade ? s_clipToView : proj->m[2][2] < 0.5f ? s_clipToText : s_clipToUi);
    // The cursor has a virtual screen of its own, as large as the picture in the window. Move it to where the controller points.
    const RECT r = Picture(); float dx = 0, dy = 0;
    const bool flat = proj->m[2][2] > 0.5f && std::signbit(proj->m[3][2]);             // unlike text and the dimmer, whose screens may be as large
    if (flat && fabsf(proj->m[1][1] * (r.bottom - r.top) - 2) < 1e-3f && fabsf(proj->m[0][0] * (r.right - r.left) - 2) < 1e-3f) {
        focus::CursorOffset(dx, dy);
        Mat4 shift = Mat4::Identity(); shift.m[3][0] = dx * 2 / (r.right - r.left); shift.m[3][1] = -dy * 2 / (r.bottom - r.top);
        m = *proj * shift * s_clipToCursor;
        if (script::touching) for (auto& row : m.m) row[2] = 2 * row[3];           // out of sight, beyond the far plane
    }
    // The cursor lies exactly on the far plane. Pull everything in by more than the rounding error, or it is
    // clipped in some frames and not in others while the head moves: it flickers.
    for (auto& row : m.m) row[2] -= 1e-5f * row[3];
    At<Mat4>(copy, CAM_PROJ) = m;
    return copy;
}

// The engine letterboxes its picture to 16:9 inside the back buffer. Ours is a whole eye, so
// render everywhere, but keep telling layout and mouse code about the 16:9 area of the window.
using FnLetterbox = void(__cdecl*)(int, int, int*, int*, int*, int*); static FnLetterbox oLetterbox;
static void __cdecl hkLetterbox(int w, int h, int* x, int* y, int* vw, int* vh) {
    if (!xr::active) { oLetterbox(w, h, x, y, vw, vh); return; }
    *x = *y = 0; *vw = w; *vh = h;
}
using FnViewportRect = int*(__cdecl*)(int*); static FnViewportRect oViewportRect;
static int* __cdecl hkViewportRect(int* out) {
    const SIZE c = d3d::ClientSize();
    if (!xr::active || c.cx < 1 || c.cy < 1) return oViewportRect(out);
    int v[4]; oLetterbox(c.cx, c.cy, &v[0], &v[1], &v[2], &v[3]);
    out[0] = v[0]; out[1] = v[1]; out[2] = v[0] + v[2]; out[3] = v[1] + v[3];
    return out;
}
RECT Picture() { int v[4]{}; hkViewportRect(v); return { v[0], v[1], v[2], v[3] }; }
using FnVoid = void(__cdecl*)(); static FnVoid oDrawBars;
static void __cdecl hkDrawBars() { if (!xr::active) oDrawBars(); }

static void PlanesFrom(const Mat4& vp, float out[5][4]) {
    auto col = [&](int c, int i) { return vp.m[i][c]; };
    for (int i = 0; i < 4; i++) {
        out[0][i] = col(3, i) + col(0, i); out[1][i] = col(3, i) - col(0, i);
        out[2][i] = col(3, i) + col(1, i); out[3][i] = col(3, i) - col(1, i);
        out[4][i] = col(2, i);
    }
    for (int p = 0; p < 5; p++) {
        float l = sqrtf(out[p][0] * out[p][0] + out[p][1] * out[p][1] + out[p][2] * out[p][2]);
        for (int i = 0; i < 4; i++) out[p][i] /= l;
    }
}


// The unmoved viewer while our own camera is used: upright, looking along -z.
static Mat4 ViewerFrame() { return PoseToMatrix(0, cosf(script::eyeYaw / 2), 0, -sinf(script::eyeYaw / 2), script::eye); }

// Keep the horizon level, except in shots that look down (or up) so steeply that the subject would
// end up out of sight: then only the part beyond the limit is applied to the world.
static Mat4 LevelAnchor(const Mat4& cam) {
    Mat4 level = YawOnly(cam);
    float pitch = asinf(std::clamp(-cam.m[2][1], -1.0f, 1.0f)), lim = g_cfg.maxLookAngle * 0.0174533f;
    float extra = pitch > lim ? pitch - lim : pitch < -lim ? pitch + lim : 0;
    return PoseToMatrix(sinf(extra / 2), 0, 0, cosf(extra / 2), { 0, 0, 0 }) * level;
}

// ---- the travelling window ----
static float s_windowYaw, s_windowPitch, s_dt;           // relative to the unmoved viewer; left and up are positive
static Mat4 TurnedFrame(float yaw, float pitch) {
    return PoseToMatrix(sinf(pitch / 2), 0, 0, cosf(pitch / 2), { 0, 0, 0 }) * PoseToMatrix(0, sinf(yaw / 2), 0, cosf(yaw / 2), { 0, 0, 0 });
}
static Mat4 WindowFrame() { return TurnedFrame(s_windowYaw, s_windowPitch); }
// Text does not travel. It stays straight ahead, unless the viewer has turned so far that it would be out of sight.
static float s_textYaw; static Mat4 s_textFrame = Mat4::Identity();
static float Wrap(float a) { return a - 6.2831853f * floorf(a / 6.2831853f + 0.5f); }
void AimWindow(const Mat4* pointer, const Mat4& head) {
    static script::State last; static float target; const bool entered = script::state != last; last = script::state;
    if (last == script::GAME_CAMERA) { s_windowYaw = s_windowPitch = s_textYaw = target = 0; return; }
    const Vec3 right = head.Row(0); const float gaze = atan2f(-right.z, right.x), k = 1 - expf(-s_dt * 12);
    if (last == script::WALK && fabsf(gaze) < 0.5f) target = 0;
    if (fabsf(Wrap(gaze - target)) > (last == script::PANEL && entered ? atanf(0.5f * uiHalfW / g_cfg.uiDistance) : 1.0f)) target = gaze;
    s_textYaw = Wrap(s_textYaw + Wrap(target - s_textYaw) * k);
    if (last == script::PANEL) {                         // upright, where the text is
        s_windowYaw = Wrap(s_windowYaw + Wrap(target - s_windowYaw) * k); s_windowPitch -= s_windowPitch * k;
    } else {
        const Mat4& ray = pointer ? *pointer : head; const float margin = pointer ? 0.8f : 0.6f, r = g_cfg.uiDistance;
        const Vec3 o = ray.Row(3), d = ray.Row(2) * -1.0f; const float b = Dot(o, d), q = b * b - Dot(o, o) + r * r;
        if (q < 0) return;
        const Vec3 p = o + d * (sqrtf(q) - b);           // where it points, at the distance of the window
        auto beyond = [](float a, float limit) { return a > limit ? a - limit : a < -limit ? a + limit : 0; };
        for (int i = 0; i < 6; i++) {                    // the two angles are not quite independent
            const Vec3 l = TransformDir(p, InverseRigid(WindowFrame()));
            s_windowYaw = Wrap(s_windowYaw - beyond(atan2f(l.x, -l.z), atanf(margin * uiHalfW / r)));
            s_windowPitch = std::clamp(s_windowPitch + beyond(atan2f(l.y, sqrtf(l.x * l.x + l.z * l.z)), atanf(margin * uiHalfH / r)), -1.1f, 1.1f);
        }
    }
    uiFrame = WindowFrame();
}

static void* s_main; static int s_onTop;                 // camera of the 3D scene, and how many scenes are drawn after it
static void CollectCameras(bool log) {
    s_over.clear(); s_diorama = 0; s_onTop = 0;
    void* main = nullptr;
    for (void* sc = *s_sceneList; sc; sc = At<void*>(sc, SCENE_NEXT)) {
        if (At<uint8_t>(sc, SCENE_HIDDEN)) continue;
        void* cam = nullptr; getSceneCamera(sc, nullptr, &cam);
        if (!cam) { if (log) Log("scene '%s' has no camera", SceneName(sc)); continue; }
        oUpdateView(cam, nullptr); oUpdateProj(cam, nullptr); s_onTop++;
        Override o{}; o.cam = cam; o.ui = IsUiScene(sc); o.fixed = o.ui && _stricmp(SceneName(sc), "ui_main.scene") != 0; o.menu = _stricmp(SceneName(sc), "ui_menu.scene") == 0;
        o.savedView = At<Mat4>(cam, CAM_VIEW); o.savedProj = At<Mat4>(cam, CAM_PROJ);
        memcpy(o.savedPlanes, &At<float>(cam, CAM_FRUSTUM), sizeof o.savedPlanes);
        if (log) {
            Mat4 w = InverseRigid(o.savedView);
            Log("scene '%s' ui=%d fx=%d cam=%p near=%g far=%g proj=(%g %g) pos=(%g %g %g) back=(%g %g %g)", SceneName(sc), o.ui, At<uint8_t>(sc, SCENE_FULLFX), cam,
                At<float>(cam, CAM_NEAR), At<float>(cam, CAM_FAR), o.savedProj.m[0][0], o.savedProj.m[1][1],
                w.m[3][0], w.m[3][1], w.m[3][2], w.m[2][0], w.m[2][1], w.m[2][2]);
        }
        o.savedDof = At<bool>(cam, CAM_DOF);
        bool dup = IsOverlayScene(sc); for (auto& e : s_over) dup |= e.cam == cam;
        if (dup) continue;
        if (!o.ui) {                                     // stacked 3D scenes each have their own world space
            Mat4 camWorld = InverseRigid(o.savedView);
            // Scaled so that the near plane, where the game's picture starts, coincides with the window.
            s_diorama = IsDioramaShot(sc, cam) ? At<float>(cam, CAM_NEAR) / g_cfg.uiDistance : 0;
            o.anchor = g_cfg.levelHorizon && !s_diorama ? LevelAnchor(camWorld) : camWorld;
            // Our own camera only turns the window.
            Vec3 off = camWorld.Row(3) - script::eye;
            if (script::state != script::GAME_CAMERA && Dot(off, off) < 1e-4f) { o.anchor = ViewerFrame(); o.anchor.SetRow(3, camWorld.Row(3)); }
            main = cam; s_onTop = 0;                     // drawn last = on top
        }
        s_over.push_back(o);
    }
    RECT rc{}; GetClientRect(d3d::window, &rc);
    // Menus without a 3D scene: a comfortable 45 degree tall panel straight ahead.
    float py = 2.414f, px = rc.right > 0 && rc.bottom > 0 ? py * rc.bottom / rc.right : py * 0.5625f; Mat4 ui = Mat4::Identity();
    for (auto& o : s_over) {
        if (o.cam != main) continue;
        px = o.savedProj.m[0][0]; py = o.savedProj.m[1][1];
        ui = InverseRigid(o.savedView) * InverseRigid(o.anchor);
    }
    if (s_diorama) { s_dioramaZoom = 0.6f * px; px /= s_dioramaZoom; py /= s_dioramaZoom; }   // 62 degrees wide, like the loading screens
    // The UI plane fills exactly the game camera's own field of view, so what the game thinks
    // is under the cursor is also what lies behind the cursor from the default head position.
    uiHalfW = g_cfg.uiDistance * g_cfg.uiScale / px; uiHalfH = g_cfg.uiDistance * g_cfg.uiScale / py;
    uiFrame = ui; s_main = main;
    s_textFrame = script::state == script::GAME_CAMERA ? ui : TurnedFrame(s_textYaw, 0);
}

// Original clip space -> flat plane in front of the viewer -> eye clip space. Sizes in metres.
static Mat4 ClipToPlane(const EyeView& eye, const Mat4& toEye, Mat4 frame, float halfW, float halfH, float distance) {
    const float s = g_cfg.worldScale;
    Mat4 plane{};
    plane.m[0][0] = halfW * s; plane.m[1][1] = halfH * s;
    plane.m[3][2] = -distance * s; plane.m[3][3] = 1;
    frame.SetRow(3, frame.Row(3) * s);
    Mat4 m = plane * frame * toEye * ProjectionRH(eye.fov, g_cfg.nearClip * s, 1000 * s);
    // Uniform scale: same picture, but w keeps its original magnitude (some shaders use it).
    for (auto& row : m.m) for (float& v : row) v /= distance * s;
    // Depth: z' = w' - k(w - z). At any pixel all UI elements lie at the same distance on the plane,
    // so this keeps the engine's draw order, and also its far clipping: menus park unwanted
    // black backdrops just beyond the far plane.
    const float k = 0.25f;
    for (auto& row : m.m) row[2] = row[3];
    m.m[2][2] += k; m.m[3][2] -= k;
    return m;
}

// The UI plane, moved close by, turned to where the viewer looks and enlarged to fill the view (t = 0), or anything
// between that and its normal place (t = 1).
static Vec3 s_headRight, s_headBack;                    // of both eyes together: some headsets have canted displays
static Mat4 ClipToView(const EyeView& eye, const Mat4& toEye, float t) {
    const float height = uiHalfH / g_cfg.uiDistance, full = std::max(height, 1.7f), close = std::min(g_cfg.uiDistance, 0.75f);
    float distance = close * powf(g_cfg.uiDistance / close, t), halfH = distance * full * powf(height / full, t);
    Vec3 back = Normalize(s_headBack * (1 - t) + uiFrame.Row(2) * t), up = Normalize(Cross(back, s_headRight * (1 - t) + uiFrame.Row(0) * t));
    Mat4 frame = uiFrame; frame.SetRow(0, Cross(up, back)); frame.SetRow(1, up); frame.SetRow(2, back);
    return ClipToPlane(eye, toEye, frame, halfH * uiHalfW / uiHalfH, halfH, distance);
}

// Between game and menu the camera flies through flat layers of bamboo (z = -75 to 34, the same in all episodes),
// which only just cover a 16:9 screen. Fill the view with them until the menu itself comes into sight.
static Mat4 MenuProjection(const Override& o, const EyeView& eye, const Mat4& toEye) {
    float t = std::clamp((InverseRigid(o.savedView).m[3][2] + 20) / 32, 0.0f, 1.0f);
    Mat4 proj = o.savedProj * ClipToView(eye, toEye, t * t * (3 - 2 * t));
    // For one frame before the flight the camera is already at its end, with a default lens. Clip that flash.
    if (o.savedProj.m[1][1] < 1.9f) for (auto& row : proj.m) row[2] = 2 * row[3];
    return proj;
}

// ---- the cursor's place in the scene ----
// It is seen in the same direction and at the same size as on the UI plane, but at the distance of the first surface there.
// That is found by testing points along the line of sight of the game's camera, the line on which the game looks for
// objects under the cursor. Distances are in multiples of that of the UI plane, and one frame old.
static float s_reach = 1, s_surface = 1, s_probeK[d3d::PROBES];
static bool InScene() { return s_main && !s_diorama && !s_menuOpen && script::pointsAtScene; }
static void ReachCursor(float dt) {                      // quick, but without a jolt at every edge
    const float want = InScene() ? s_surface * 0.98f : 1;
    s_reach *= powf(want / s_reach, 1 - expf(-dt * 25));
}
static void ProbeSurface(const EyeView& eye) {
    if (!InScene()) { s_surface = 1; return; }
    const float s = g_cfg.worldScale, farthest = 40 / g_cfg.uiDistance, nearest = (script::firstPerson ? 1.0f : 0.35f) / g_cfg.uiDistance;   // beyond his own hands
    const RECT r = Picture(); float x, y; focus::Cursor(x, y);
    const Vec3 p{ ((x - r.left) / (r.right - r.left) * 2 - 1) * uiHalfW, (1 - (y - r.top) / (r.bottom - r.top) * 2) * uiHalfH, -g_cfg.uiDistance };
    const Vec3 dir = TransformDir(p, uiFrame) * s;
    // Most points cover everything; the others lie close to the surface found last time, for precision.
    const int fine = 32, coarse = d3d::PROBES - fine;
    for (int i = 0; i < d3d::PROBES; i++)
        s_probeK[i] = i < coarse ? nearest * powf(farthest / nearest, i / (coarse - 1.0f)) : std::clamp(s_surface * (1 + 0.08f * ((i - coarse) / (fine - 1.0f) - 0.5f) * 2), nearest, farthest);
    std::sort(s_probeK, s_probeK + d3d::PROBES);
    Mat4 pose = eye.pose; pose.SetRow(3, pose.Row(3) * s);
    Mat4 toClip = InverseRigid(pose);
    for (auto& o : s_over) if (o.cam == s_main) toClip = toClip * o.proj;
    Vec3 at[d3d::PROBES];
    for (int i = 0; i < d3d::PROBES; i++) {
        const Vec3 q = dir * s_probeK[i]; float c[4];
        for (int j = 0; j < 4; j++) c[j] = q.x * toClip.m[0][j] + q.y * toClip.m[1][j] + q.z * toClip.m[2][j] + toClip.m[3][j];
        at[i] = { -100, -100, 0 };                       // out of sight counts as hidden
        if (c[3] < 1e-3f || fabsf(c[0]) >= c[3] || fabsf(c[1]) >= c[3]) { if (i == d3d::PROBES - 1) return; continue; }      // all: keep the distance
        at[i] = { (c[0] / c[3] * 0.5f + 0.5f) * d3d::eyeW, (0.5f - c[1] / c[3] * 0.5f) * d3d::eyeH, std::clamp(c[2] / c[3], 0.0f, 1.0f) };
    }
    d3d::ProbeDepth(at, s_onTop);
}
static void ReadSurface() {
    bool hidden[d3d::PROBES]; if (!d3d::ProbeRead(hidden) || !InScene()) return;
    int i = 0; while (i < d3d::PROBES && hidden[i]) i++;                              // something nearer that only this eye sees in the way
    if (i == d3d::PROBES) { s_surface = s_probeK[0]; return; }
    while (i < d3d::PROBES && !hidden[i]) i++;
    s_surface = i == d3d::PROBES ? s_probeK[i - 1] : (s_probeK[i - 1] + s_probeK[i]) * 0.5f;
}

// The name of what a hand touches floats a little above the hand and faces the viewer. (tracking space, metres)
static Vec3 s_fingers[2], s_headAt;
static void FindFingers() {                              // where they are drawn; without a body, where the viewer's are
    for (int h = 0; h < 2; h++) s_fingers[h] = g_cfg.showBody && body::posed[h] ? TransformPoint(body::fingers[h], InverseRigid(ViewerFrame())) * (1 / g_cfg.worldScale) : xr::hand[h].Row(3) - xr::hand[h].Row(1) * 0.06f;
}
static Mat4 ClipToName(const EyeView& eye, const Mat4& toEye, int h) {
    Vec3 at = s_fingers[h]; at.y = std::max(at.y, xr::hand[h].m[3][1]) + 0.09f; Vec3 back = s_headAt - at;
    const float far_ = std::max(sqrtf(Dot(back, back)), 0.2f);
    back = Normalize(back); Vec3 right = Cross({ 0, 1, 0 }, back); right = Dot(right, right) > 1e-4f ? Normalize(right) : s_headRight;
    Mat4 frame = Mat4::Identity(); frame.SetRow(0, right); frame.SetRow(1, Cross(back, right)); frame.SetRow(2, back);
    const float distance = std::max(far_ - 0.05f, 0.15f), halfH = distance * 0.45f;      // on the viewer's side of the hand; always looks equally large
    frame.SetRow(3, at + back * far_);
    return ClipToPlane(eye, toEye, frame, halfH * uiHalfW / uiHalfH, halfH, distance);
}

static void SetEye(const EyeView& eye) {
    const float s = g_cfg.worldScale;
    Mat4 pose = eye.pose; pose.SetRow(3, pose.Row(3) * s);
    Mat4 toEye = InverseRigid(pose);
    s_clipToUi = ClipToPlane(eye, toEye, uiFrame, uiHalfW, uiHalfH, g_cfg.uiDistance);
    s_clipToText = ClipToPlane(eye, toEye, s_textFrame, uiHalfW, uiHalfH, g_cfg.uiDistance);
    s_clipToCursor = ClipToPlane(eye, toEye, uiFrame, uiHalfW * s_reach, uiHalfH * s_reach, g_cfg.uiDistance * s_reach);
    s_clipToView = ClipToView(eye, toEye, 0);
    for (int h = 0; h < 2; h++) s_clipToName[h] = ClipToName(eye, toEye, h);
    s_screenCamCount = 0;
    if (s_diorama) d3d::MaskAround(InverseRigid(eye.pose) * ProjectionRH(eye.fov, 0.01f, 1000), uiHalfW / g_cfg.uiScale, uiHalfH / g_cfg.uiScale, g_cfg.uiDistance);
    else d3d::MaskOff();
    for (auto& o : s_over) {
        float zn = std::min(At<float>(o.cam, CAM_NEAR), g_cfg.nearClip * s), zf = std::max(At<float>(o.cam, CAM_FAR), zn * 100);
        if (o.ui) {
            o.view = o.savedView;
            o.proj = o.menu ? MenuProjection(o, eye, toEye) : o.savedProj * (o.fixed ? s_clipToText : s_clipToUi);
        } else {
            o.view = InverseRigid(o.anchor) * toEye;
            o.proj = ProjectionRH(eye.fov, zn, zf);
            if (s_diorama) {
                Mat4 mini = eye.pose, zoom = Mat4::Identity(); mini.SetRow(3, mini.Row(3) * s_diorama);
                zoom.m[0][0] = zoom.m[1][1] = s_dioramaZoom;
                // The zoom is part of the projection because the engine expects a rigid view matrix.
                o.view = InverseRigid(o.anchor) * InverseRigid(mini);
                o.proj = mini * zoom * InverseRigid(mini) * o.proj;
                // Clip at the window, which is not parallel to the eye: z' = k * depth behind the window.
                const float k = 0.25f;
                for (int i = 0; i < 4; i++) o.proj.m[i][2] = -k * mini.m[i][2];
                o.proj.m[3][2] -= k * At<float>(o.cam, CAM_NEAR);
            }
            PlanesFrom(o.view * o.proj, o.planes);
        }
        Apply(o);
    }
}

static bool Pressed(int vk) { static bool was[256]; bool d = (GetAsyncKeyState(vk) & 0x8000) && GetForegroundWindow() == d3d::window; bool p = d && !was[vk]; was[vk] = d; return p; }
static bool HotKeys() {
    if (Pressed(VK_HOME)) xr::Recenter();
    float k = Pressed(VK_PRIOR) ? 1.1f : Pressed(VK_NEXT) ? 1 / 1.1f : 0;
    if (k) { g_cfg.worldScale *= k; ConfigSaveFloat("VR", "WorldScale", g_cfg.worldScale); Log("WorldScale %g", g_cfg.worldScale); }
    if (Pressed(VK_END)) g_cfg.levelHorizon = !g_cfg.levelHorizon;
    if (Pressed(VK_DELETE)) { g_cfg.followCamera = !g_cfg.followCamera; Log("Follow camera %s", g_cfg.followCamera ? "on" : "off"); }
    if (Pressed(VK_INSERT)) return true;                 // save both eye images and list the scenes
    if (g_cfg.simulate) {                                // scripted testing: re-read the pose, dump on request
        static int n; if (++n % 15 == 0) { ConfigLoad(); return DeleteFileA((g_dir + "TomiVR.dump").c_str()) != 0; }
    }
    return false;
}

// Sticks and keys -> follow camera. Runs before the cameras are read, so its result is in this frame.
static float UpdateFollowCamera(EyeView* eyes) {     // returns the time since the last frame
    static LARGE_INTEGER f, last; LARGE_INTEGER now; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    float dt = last.QuadPart ? std::min((float)(now.QuadPart - last.QuadPart) / f.QuadPart, 0.1f) : 0; last = now;
    if (!eyes) { script::Frame(false, dt, 0, 0, 0, 0, 0, {}); return dt; }
    float turn = fabsf(xr::turn) > 0.2f ? xr::turn : 0;
    if (GetForegroundWindow() == d3d::window) turn += (GetAsyncKeyState('E') & 0x8000 ? 1.0f : 0) - (GetAsyncKeyState('Q') & 0x8000 ? 1.0f : 0);
    turn = std::clamp(turn, -1.0f, 1.0f);
    float degrees = turn * g_cfg.turnSpeed * dt;
    if (g_cfg.snapTurn > 0) {
        static bool armed = true; degrees = 0;
        if (armed && fabsf(turn) > 0.7f) { degrees = turn > 0 ? g_cfg.snapTurn : -g_cfg.snapTurn; armed = false; }
        if (fabsf(turn) < 0.4f) armed = true;
    }
    // Forward on the stick is where you look in first person. In third person looking around must not steer him, as the view
    // follows him: there it is away from the camera.
    Vec3 back = eyes[0].pose.Row(2); float head = g_cfg.firstPerson && back.x * back.x + back.z * back.z > 0.01f ? atan2f(back.x, back.z) : 0;
    float x = xr::walkX, y = xr::walkY; if (x * x + y * y < 0.3f * 0.3f) x = y = 0;
    float l = sqrtf(x * x + y * y); if (l > 0) { x /= l; y /= l; }                  // the game has one walking speed
    // The game's directions are relative to its camera, and foreshortened by the camera's pitch.
    const float a = head - s_windowYaw, forward = (y * cosf(a) + x * sinf(a)) / cosf(s_windowPitch);
    for (int h = 0; h < 2; h++) {                        // where his hands are drawn; without a body, where the viewer's are
        if (!script::firstPerson || !xr::handValid[h]) continue;
        script::touch.hands |= 1 << h;
        script::touch.at[h] = g_cfg.showBody && body::posed[h] ? body::fingers[h] : TransformPoint((xr::hand[h].Row(3) - xr::hand[h].Row(1) * 0.06f) * g_cfg.worldScale, ViewerFrame());
    }
    degrees += xr::swing; xr::swing = 0;
    // Roomscale: when the player walks around the room, Guybrush goes along as far as the floor allows, and the centre follows him.
    // Loosely, so that he does not fidget with every movement of the head.
    const bool room = g_cfg.roomscale && !g_cfg.simulate, wasGame = script::state == script::GAME_CAMERA; const float s = g_cfg.worldScale, slack = 0.1f;
    Vec3 off = (eyes[0].pose.Row(3) + eyes[1].pose.Row(3)) * 0.5f; off.y = 0;
    const float far_ = sqrtf(Dot(off, off)); Vec3 want = off * (room && script::firstPerson && far_ > slack ? 1 - slack / far_ : 0);
    script::Frame(true, dt, degrees, x * cosf(a) - y * sinf(a), forward, s_windowYaw * 57.29578f, s_windowPitch * 57.29578f, TransformDir(want * s, ViewerFrame()));
    if (room && script::firstPerson) {
        Vec3 by = TransformDir(script::stepped, InverseRigid(ViewerFrame())) * (1 / s);
        if (l > 0) by = by + (want - by) * (1 - expf(-dt * 3));      // he could not follow, and now walks on: take the player back to him
        xr::MoveCenter(wasGame ? off : by, eyes);        // after a cutscene the player starts out in his place
    }
    s_dt = dt;
    return dt;
}

// In first person his body follows the viewer's head and hands.
static void PoseBody(const EyeView* eyes, float dt) {
    if (!script::firstPerson || !g_cfg.showBody) return;
    const float s = g_cfg.worldScale;
    body::View v; strcpy_s(v.player, script::player); v.moving = script::moving;
    v.rig = ViewerFrame();
    auto toWorld = [&](Mat4 m) { m.SetRow(3, m.Row(3) * s); return m * v.rig; };
    Mat4 head = eyes[0].pose; head.SetRow(0, s_headRight); head.SetRow(1, Normalize(Cross(s_headBack, s_headRight))); head.SetRow(2, s_headBack);
    head.SetRow(3, (eyes[0].pose.Row(3) + eyes[1].pose.Row(3)) * 0.5f);
    v.head = toWorld(head);
    for (int h = 0; h < 2; h++) { v.handValid[h] = xr::handValid[h]; if (v.handValid[h]) v.hand[h] = toWorld(xr::hand[h]); }
    body::Begin(v, dt);
}

static bool __cdecl hkRenderFrame() {
    if (!xr::active) return oRenderFrame();
    bool dump = HotKeys();
    EyeView eyes[2];
    if (!xr::BeginFrame(eyes)) { UpdateFollowCamera(nullptr); return oRenderFrame(); }   // headset idle: Present shows the flat image
    float dt = UpdateFollowCamera(eyes);
    CollectCameras(dump);
    s_menuOpen = false; for (auto& o : s_over) s_menuOpen |= o.menu;
    ReachCursor(dt);
    s_headRight = Normalize(eyes[0].pose.Row(0) + eyes[1].pose.Row(0)); s_headBack = Normalize(eyes[0].pose.Row(2) + eyes[1].pose.Row(2));
    s_headAt = (eyes[0].pose.Row(3) + eyes[1].pose.Row(3)) * 0.5f;
    PoseBody(eyes, dt);
    bool result = false; int got = 0;
    s_applying = true;
    for (int e = 0; e < 2; e++) {
        SetEye(eyes[e]);
        if (e == 1) ProbeSurface(eyes[e]);
        d3d::captureEye = e; d3d::capturedThisPass = false;
        result = oRenderFrame();
        got += d3d::capturedThisPass;
    }
    d3d::captureEye = -1; s_applying = false; d3d::MaskOff();
    FindFingers();
    body::End();
    for (auto& o : s_over) {
        At<Mat4>(o.cam, CAM_VIEW) = o.savedView; At<Mat4>(o.cam, CAM_PROJ) = o.savedProj;
        memcpy(&At<float>(o.cam, CAM_FRUSTUM), o.savedPlanes, sizeof o.savedPlanes); At<bool>(o.cam, CAM_DOF) = o.savedDof;
    }
    if (got == 2) d3d::UpdateMirror(true);
    static LARGE_INTEGER f, last; static float ms; LARGE_INTEGER now; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    if (!last.QuadPart) last = now;
    ms += ((now.QuadPart - last.QuadPart) * 1000.0f / f.QuadPart - ms) * 0.05f; last = now;
    if (dump) { Log("Eyes captured: %d, average frame %.2f ms", got, ms); d3d::DumpEyes(); }
    xr::EndFrame(got == 2);
    ReadSurface();
    return result;
}

void SetResolution(uint32_t w, uint32_t h) { if (s_width) { *s_width = w; *s_height = h; } }

template <class T> static bool Hook(uint8_t* at, T detour, T* orig) { return MH_CreateHook(at, (void*)detour, (void**)orig) == MH_OK && MH_EnableHook(at) == MH_OK; }

bool Install() {
    static int state = -1; if (state >= 0) return state == 1;
    state = 0;
    uint8_t* frame  = Find("RenderFrame",    "51 56 E8 ?? ?? ?? ?? 8B 35 ?? ?? ?? ?? 85 F6 74 14 80 7E 25 00 75 07 8B CE E8 ?? ?? ?? ?? 8B 76 0C 85 F6 75 EC 80 3D ?? ?? ?? ?? 00 74 10 FF 05 ?? ?? ?? ?? E8 ?? ?? ?? ?? B0 01 5E 59 C3");
    uint8_t* view   = Find("CameraView",     "83 EC 5C 57 8B F9 80 BF 8D 01 00 00 00 0F 84 ?? ?? ?? ?? 8B 87 A8 00 00 00 53 55 56 85 C0 0F 84 ?? ?? ?? ?? 8B 70 5C F6 46 18 01");
    uint8_t* proj   = Find("CameraProj",     "83 EC 20 56 57 8B 3D ?? ?? ?? ?? 8B F1 3B BE A4 00 00 00 0F 84 ?? ?? ?? ?? D9 86 B0 00 00 00 8D 44 24 08 D9 5C 24 0C 50 D9 86 B4 00 00 00");
    uint8_t* scam   = Find("SceneCamera",    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 53 33 DB 55 8D A9 08 02 00 00 89 5C 24 08 8B 45 00 3B C3 74 21");
    uint8_t* aspect = Find("GetAspect",      "33 C0 83 EC 08 38 05 ?? ?? ?? ?? 74 0A D9 05 ?? ?? ?? ?? 83 C4 08 C3");
    uint8_t* screen = Find("ScreenCamera",   "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 A1 ?? ?? ?? ?? 55 56 8B 74 24 1C 57 85 C0 74 6F B9 40 00 00 00 8B D6 8D 78 64");
    uint8_t* letter = Find("Letterbox",      "83 EC 10 E8 ?? ?? ?? ?? D9 5C 24 08 DB 44 24 14 D9 1C 24 DB 44 24 18 D9 5C 24 04 D9 04 24 D9 C0 D9 44 24 04 D9 C0 DE FA D9 C9 D9 5C 24 04 D9 44 24 04 D9 44 24 08 D8 D1 DF E0 DD D9");
    uint8_t* vrect  = Find("ViewportRect",   "83 EC 18 80 3D ?? ?? ?? ?? 00 74 40 A1 ?? ?? ?? ?? 8B 08 56 57 8D 54 24 08 52 50 8B 81 C0 00 00 00 FF D0 8B 44 24 24 8B 4C 24 08");
    uint8_t* bars   = Find("LetterboxBars",  "83 EC 68 80 3D ?? ?? ?? ?? 00 53 55 56 57 0F 84 ?? ?? ?? ?? 8D 4C 24 5C E8 ?? ?? ?? ?? 8D 44 24 5C 50 E8 ?? ?? ?? ?? 8D 4C 24 18 51 8D 54 24 18 52 8B 15 ?? ?? ?? ?? 8D 44 24 28 50");
    if (!letter || !vrect || !bars || !screen || !frame || !view || !proj || !scam || !aspect || aspect[0x28] != 0xE8) { Log("Unsupported game version"); return false; }
    s_sceneList = *(void***)(frame + 9);
    uint8_t* size = aspect + 0x2D + *(int32_t*)(aspect + 0x29);   // GetRenderSize(int* w, int* h)
    if (size[4] != 0x8B || size[5] != 0x0D || size[0x10] != 0xA1) { Log("GetRenderSize not recognised"); return false; }
    s_width = *(uint32_t**)(size + 6); s_height = *(uint32_t**)(size + 0x11);
    getSceneCamera = (FnSceneCam)scam;
    if (!Hook(frame, &hkRenderFrame, &oRenderFrame) || !Hook(view, &hkUpdateView, &oUpdateView) || !Hook(proj, &hkUpdateProj, &oUpdateProj) || !Hook(screen, &hkScreenCam, &oScreenCam) ||
        !Hook(letter, &hkLetterbox, &oLetterbox) || !Hook(vrect, &hkViewportRect, &oViewportRect) || !Hook(bars, &hkDrawBars, &oDrawBars)) { Log("Engine hooks failed"); return false; }
    // Optional: without these he is invisible in first person.
    body::Install(Find("Animate",         "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 56 8B F1 8B 46 44 3B 05 ?? ?? ?? ?? 0F 84 ?? ?? ?? ?? 8B 46 08 8B 48 5C 8B 49 5C"),
                  Find("BonePalette",     "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 81 EC AC 01 00 00 A1 ?? ?? ?? ?? 53 55 56 57 8B BC 24 CC 01 00 00 D9 47 0C 83 E0 FE"));
    // Optional: without these the game keeps its own cameras.
    script::Install(Find("LuaRun",        "50 51 E8 ?? ?? ?? ?? 83 C4 08 83 C6 04 85 C0 75 13 8B 15 ?? ?? ?? ?? 53 6A FF 53 52 E8"),
                    Find("LuaSetTop",     "8B 4C 24 08 8B 44 24 04 85 C9 78 37 8B 50 0C 03 C9 03 C9 03 C9 03 D1 39 50 08 73"),
                    Find("LuaToLString",  "56 8B 74 24 08 57 8B 7C 24 10 8B CF 8B D6 E8 ?? ?? ?? ?? 83 78 04 04 74 3E"),
                    Find("LuaPushNumber", "8B 44 24 04 D9 44 24 08 8B 48 08 D9 19 C7 41 04 03 00 00 00 83 40 08 08 C3"),
                    Find("LuaRawGetI",    "8B 4C 24 08 56 8B 74 24 08 8B D6 E8 ?? ?? ?? ?? 8B 4C 24 10 8B 10 51 52 E8 ?? ?? ?? ?? 8B 4E 08 8B 10 89 11"),
                    Find("LuaType",       "8B 4C 24 08 8B 54 24 04 E8 ?? ?? ?? ?? 3D ?? ?? ?? ?? 75 04 83 C8 FF C3 8B 40 04 C3"));
    state = 1; return true;
}
}
