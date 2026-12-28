#include "Common.h"
#include <cstdarg>

std::string g_dir;
Config g_cfg;
static FILE* s_log;

void LogInit(HMODULE self) {
    char p[MAX_PATH]; GetModuleFileNameA(self, p, MAX_PATH);
    g_dir = p; g_dir.resize(g_dir.find_last_of('\\') + 1);
    s_log = _fsopen((g_dir + "TomiVR.log").c_str(), "w", _SH_DENYWR);
}
void Log(const char* fmt, ...) {
    if (!s_log) return;
    va_list a; va_start(a, fmt); vfprintf(s_log, fmt, a); va_end(a);
    fputc('\n', s_log); fflush(s_log);
}

static std::string IniPath() { return g_dir + "TomiVR.ini"; }
static float GetF(const char* sec, const char* key, float def) {
    char b[64]; GetPrivateProfileStringA(sec, key, "", b, sizeof b, IniPath().c_str());
    char* end; float v = strtof(b, &end); return (end == b || !std::isfinite(v)) ? def : v;
}
static int GetI(const char* sec, const char* key, int def) { return GetPrivateProfileIntA(sec, key, def, IniPath().c_str()); }

void ConfigLoad() {
    Config c;
    c.enabled         = GetI("VR", "Enabled", c.enabled) != 0;
    c.worldScale      = std::clamp(GetF("VR", "WorldScale", c.worldScale), 0.01f, 1000.0f);
    c.uiDistance      = std::clamp(GetF("VR", "UIDistance", c.uiDistance), 0.3f, 100.0f);
    c.uiScale         = std::clamp(GetF("VR", "UIScale", c.uiScale), 0.1f, 5.0f);
    c.levelHorizon    = GetI("VR", "LevelHorizon", c.levelHorizon) != 0;
    c.maxLookAngle    = std::clamp(GetF("VR", "MaxLookAngle", c.maxLookAngle), 0.0f, 90.0f);
    c.depthOfField    = GetI("VR", "DepthOfField", c.depthOfField) != 0;
    c.resolutionScale = std::clamp(GetF("VR", "ResolutionScale", c.resolutionScale), 0.25f, 2.0f);
    c.nearClip        = std::clamp(GetF("VR", "NearClip", c.nearClip), 0.005f, 1.0f);
    c.followCamera    = GetI("Camera", "Follow", c.followCamera) != 0;
    c.followDistance  = std::clamp(GetF("Camera", "Distance", c.followDistance), 1.0f, 10.0f);
    c.followHeight    = std::clamp(GetF("Camera", "Height", c.followHeight), 0.2f, 5.0f);
    c.followShoulder  = std::clamp(GetF("Camera", "Shoulder", c.followShoulder), -2.0f, 2.0f);
    c.firstPerson     = GetI("Camera", "FirstPerson", c.firstPerson) != 0;
    c.eyeHeight       = std::clamp(GetF("Camera", "EyeHeight", c.eyeHeight), 0.2f, 5.0f);
    c.roomscale       = GetI("Camera", "Roomscale", c.roomscale) != 0;
    c.showBody        = GetI("Camera", "ShowBody", c.showBody) != 0;
    c.followAutoTurn  = std::clamp(GetF("Camera", "AutoTurn", c.followAutoTurn), 0.0f, 360.0f);
    c.turnSpeed       = std::clamp(GetF("Camera", "TurnSpeed", c.turnSpeed), 10.0f, 360.0f);
    c.snapTurn        = std::clamp(GetF("Camera", "SnapTurn", c.snapTurn), 0.0f, 90.0f);
    c.shadows         = std::clamp(GetF("VR", "Shadows", c.shadows), 0.0f, 1.0f);
    c.controllers     = GetI("Input", "Controllers", c.controllers) != 0;
    c.cursorSmoothing = std::clamp(GetF("Input", "CursorSmoothing", c.cursorSmoothing), 0.0f, 10.0f);
    c.vibration = std::clamp(GetF("Input", "Vibration", c.vibration), 0.0f, 3.0f);
    c.keyInventory    = GetI("Input", "InventoryKey", c.keyInventory);
    c.keyMenu         = GetI("Input", "MenuKey", c.keyMenu);
    c.simulate        = GetI("Simulate", "Enabled", c.simulate) != 0;
    c.simWidth        = std::clamp(GetI("Simulate", "Width", c.simWidth), 64, 8192);
    c.simHeight       = std::clamp(GetI("Simulate", "Height", c.simHeight), 64, 8192);
    c.simX = GetF("Simulate", "X", 0); c.simY = GetF("Simulate", "Y", 0); c.simZ = GetF("Simulate", "Z", 0);
    c.simYaw = GetF("Simulate", "YawDegrees", 0); c.simPitch = GetF("Simulate", "PitchDegrees", 0);
    c.simIpd = GetF("Simulate", "IPD", c.simIpd);
    c.simStickX = GetF("Simulate", "StickX", 0); c.simStickY = GetF("Simulate", "StickY", 0); c.simTurn = GetF("Simulate", "Turn", 0);
    c.simLeftClick = GetI("Simulate", "LeftClick", 0) != 0; c.simRightClick = GetI("Simulate", "RightClick", 0) != 0;
    for (int h = 0; h < 2; h++) {
        char b[128]; float* v = c.simHand[h]; GetPrivateProfileStringA("Simulate", h ? "RightHand" : "LeftHand", "", b, sizeof b, IniPath().c_str());
        c.simHandValid[h] = sscanf_s(b, "%f ,%f ,%f ,%f ,%f ,%f", v, v + 1, v + 2, v + 3, v + 4, v + 5) == 6;
    }
    g_cfg = c;
}
void ConfigSaveFloat(const char* section, const char* key, float v) {
    char b[32]; sprintf_s(b, "%g", v); WritePrivateProfileStringA(section, key, b, IniPath().c_str());
}

Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++)
        r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
    return r;
}
Mat4 InverseRigid(const Mat4& a) {
    Mat4 r = Mat4::Identity();
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r.m[i][j] = a.m[j][i];
    Vec3 t = a.Row(3);
    r.m[3][0] = -Dot(t, a.Row(0)); r.m[3][1] = -Dot(t, a.Row(1)); r.m[3][2] = -Dot(t, a.Row(2));
    return r;
}
Vec3 TransformDir(Vec3 d, const Mat4& m) { return m.Row(0) * d.x + m.Row(1) * d.y + m.Row(2) * d.z; }
Vec3 TransformPoint(Vec3 p, const Mat4& m) { return TransformDir(p, m) + m.Row(3); }

Mat4 PoseToMatrix(float x, float y, float z, float w, Vec3 p) {
    Mat4 r = Mat4::Identity();
    r.SetRow(0, { 1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y) });
    r.SetRow(1, { 2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x) });
    r.SetRow(2, { 2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y) });
    r.SetRow(3, p);
    return r;
}
Mat4 YawOnly(const Mat4& a) {
    Vec3 back = a.Row(2);
    // Looking almost straight up/down: heading comes from the head's up vector instead.
    if (back.x * back.x + back.z * back.z < 0.01f) back = a.Row(1) * (back.y > 0 ? -1.0f : 1.0f);
    back.y = 0; back = Normalize(back);
    Mat4 r = Mat4::Identity();
    r.SetRow(0, Cross({ 0, 1, 0 }, back)); r.SetRow(2, back); r.SetRow(3, a.Row(3));
    return r;
}
Mat4 ProjectionRH(const Fov& f, float n, float zf) {
    float l = tanf(f.l), r = tanf(f.r), u = tanf(f.u), d = tanf(f.d);
    Mat4 p{};
    p.m[0][0] = 2 / (r - l); p.m[1][1] = 2 / (u - d);
    p.m[2][0] = (r + l) / (r - l); p.m[2][1] = (u + d) / (u - d);
    p.m[2][2] = zf / (n - zf); p.m[2][3] = -1;
    p.m[3][2] = n * zf / (n - zf);
    return p;
}
