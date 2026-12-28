// Guybrush's body in first person: his skeleton is posed so that his neck stays under the viewer's head and his hands
// reach for the controllers, and his head is not drawn. Done just before a frame is drawn and undone right after it, so
// the game's logic only ever sees its own animation.
#include "Common.h"
#include <utility>
#include "MinHook.h"

namespace body {
bool available, posed[2]; Vec3 fingers[2];
static bool s_installed;

// ---- engine structures (identical in episodes 1-5) ----
struct Quat { float x, y, z, w; };
struct Xf { Quat q; Vec3 p; };                           // rotate, then move
struct Node {                                            // a joint, or the root of an agent (character, prop)
    void* vtbl; void* pad[3]; uint64_t name; uint32_t flags; Xf local, global; uint32_t unknown; void* agent; Node *parent, *child, *previous, *next;
};
static_assert(offsetof(Node, local) == 0x1C && offsetof(Node, global) == 0x38 && offsetof(Node, agent) == 0x58 && offsetof(Node, next) == 0x68, "layout");
struct Bone { Node* node; uint32_t pad[7]; Quat bindQ; Vec3 bindP; uint32_t pad2[10]; };
static_assert(sizeof(Bone) == 100 && offsetof(Bone, bindP) == 0x30, "layout");
struct Skeleton { void* vtbl; void* pad; uint8_t* agent; void* pad2[3]; int count; int pad3; Bone* bones; };
struct Palette { uint32_t pad[3]; Mat4* matrices; uint32_t count; };
struct PaletteKey { Skeleton* skeleton; uint8_t* mesh; int group; };
enum : int { AGENT_NODE = 0x5C, AGENT_NAME = 0x50, MESH_GROUPS = 0xF8 };
static Node* RootOf(const Skeleton* s) { return *(Node**)(s->agent + AGENT_NODE); }

// ---- maths ----
static Quat operator*(Quat a, Quat b) {                  // b first, then a
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
static Quat Inv(Quat q) { return { -q.x, -q.y, -q.z, q.w }; }
static Vec3 Rotate(Vec3 v, Quat q) { return TransformDir(v, PoseToMatrix(q.x, q.y, q.z, q.w, { 0, 0, 0 })); }
static Xf operator*(const Xf& parent, const Xf& local) { return { parent.q * local.q, parent.p + Rotate(local.p, parent.q) }; }
static Xf Inv(const Xf& a) { Quat q = Inv(a.q); return { q, Rotate(a.p * -1.0f, q) }; }
static Quat Normalized(Quat q) { float l = 1 / sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); return { q.x * l, q.y * l, q.z * l, q.w * l }; }
static Quat Halfway(Quat a, Quat b) {
    float s = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -1.0f : 1.0f;
    return Normalized({ a.x + s * b.x, a.y + s * b.y, a.z + s * b.z, a.w + s * b.w });
}
static Quat ToQuat(const Mat4& m) {
    float t = m.m[0][0] + m.m[1][1] + m.m[2][2];
    if (t > 0) { float s = 2 * sqrtf(t + 1); return { (m.m[1][2] - m.m[2][1]) / s, (m.m[2][0] - m.m[0][2]) / s, (m.m[0][1] - m.m[1][0]) / s, s / 4 }; }
    int i = m.m[1][1] > m.m[0][0] ? 1 : 0; if (m.m[2][2] > m.m[i][i]) i = 2;
    int j = (i + 1) % 3, k = (i + 2) % 3; float q[3], s = 2 * sqrtf(std::max(1 + m.m[i][i] - m.m[j][j] - m.m[k][k], 1e-9f));
    q[i] = s / 4; q[j] = (m.m[i][j] + m.m[j][i]) / s; q[k] = (m.m[i][k] + m.m[k][i]) / s;
    return Normalized({ q[0], q[1], q[2], (m.m[j][k] - m.m[k][j]) / s });
}
static Mat4 Frame(Vec3 along, Vec3 side) {
    Mat4 m = Mat4::Identity(); Vec3 a = Normalize(along), b = Normalize(side - a * Dot(side, a));
    m.SetRow(0, a); m.SetRow(1, b); m.SetRow(2, Cross(a, b)); return m;
}
// The rotation that takes one pair of directions to another; the second of each only decides the roll.
static Quat Turn(Vec3 fromAlong, Vec3 fromSide, Vec3 toAlong, Vec3 toSide) { return ToQuat(InverseRigid(Frame(fromAlong, fromSide)) * Frame(toAlong, toSide)); }
static float Wrap(float a) { return a - 6.2831853f * floorf(a / 6.2831853f + 0.5f); }

static uint64_t Crc(const char* s) {                     // the engine's names: CRC-64 of the lower case string
    uint64_t c = 0;
    for (; *s; s++) { c ^= (uint64_t)(uint8_t)tolower(*s) << 56; for (int i = 0; i < 8; i++) c = c >> 63 ? (c << 1) ^ 0x42F0E1EBA9EA3693ull : c << 1; }
    return c;
}

// ---- posing ----
using FnAnimate = void(__fastcall*)(Skeleton*, void*);
using FnPalette = Palette*(__cdecl*)(PaletteKey*);
static FnAnimate oAnimate; static FnPalette oPalette;
static bool s_wanted; static Skeleton *s_posed, *s_seen; static View s_view; static uint64_t s_name; static float s_dt, s_yaw;   // s_yaw: his heading relative to the view's
static std::vector<bool> s_head; static Vec3 s_neck;     // bones that are not drawn; where they shrink to, in his own space
struct Saved { Node* node; Xf local; };
static std::vector<Saved> s_saved;

static Xf Global(const Node* n) { return n->parent ? Global(n->parent) * n->local : n->local; }
static void Invalidate(Node* n) { n->flags &= ~1u; for (Node* c = n->child; c; c = c->next) Invalidate(c); }
static void SetLocal(Node* n, const Xf& x) { s_saved.push_back({ n, n->local }); n->local = x; Invalidate(n); }
static void SetGlobal(Node* n, const Xf& x) { SetLocal(n, n->parent ? Inv(Global(n->parent)) * x : x); }

static const Bone* Find(const Skeleton* s, const char* name) {
    uint64_t id = Crc(name);
    for (int i = 0; i < s->count; i++) if (s->bones[i].node->name == id) return &s->bones[i];
    return nullptr;
}
static bool Below(const Node* n, const Node* top) { for (; n; n = n->parent) if (n == top) return true; return false; }

// Modelled with the arms stretched out sideways, palms down: the thumbs and, by our choice, the inside of the elbows point forward.
static void PoseArm(Skeleton* s, int side, const Mat4& hand, float yaw) {
    const char* names[2][4] = { { "Shoulder_L", "Arm_L", "Elbow_L", "Wrist_L" }, { "Shoulder_R", "Arm_R", "Elbow_R", "Wrist_R" } };
    const Bone* b[4]; for (int i = 0; i < 4; i++) if (!(b[i] = Find(s, names[side][i]))) return;
    const Bone *clavicle = b[0], *upper = b[1], *lower = b[2], *wrist = b[3];
    const Vec3 outward{ side ? -1.0f : 1.0f, 0, 0 }, back{ 0, 0, -1 };
    // Grip pose: -y runs from the wrist to the knuckles, -z to the side of the thumb. Its origin is in the palm.
    const Vec3 fingers = hand.Row(1) * -1.0f, thumb = hand.Row(2) * -1.0f, shoulder = Global(upper->node).p;
    const Vec3 upperBind = lower->bindP - upper->bindP, lowerBind = wrist->bindP - lower->bindP;
    const float a = sqrtf(Dot(upperBind, upperBind)), c = sqrtf(Dot(lowerBind, lowerBind));
    Vec3 reach = hand.Row(3) - fingers * 0.08f - shoulder;
    const float want = sqrtf(Dot(reach, reach)), d = std::clamp(want, fabsf(a - c) + 0.02f, (a + c) * 0.999f);
    const Vec3 dir = want > 1e-4f ? reach * (1 / want) : Vec3{ 0, -1, 0 };
    // Elbows hang down, a little outward and behind.
    const float sy = sinf(yaw), cy = cosf(yaw); auto turned = [&](Vec3 v) { return Vec3{ v.x * cy + v.z * sy, v.y, v.z * cy - v.x * sy }; };
    Vec3 pole = Vec3{ 0, -1, 0 } + turned(outward) * 0.35f + turned(back) * 0.45f; pole = Normalize(pole - dir * Dot(pole, dir));
    const float along = (a * a + d * d - c * c) / (2 * d), up = sqrtf(std::max(a * a - along * along, 0.0f));
    const Vec3 elbow = shoulder + dir * along + pole * up, end = shoulder + dir * d;

    body::fingers[side] = end + fingers * 0.14f; posed[side] = true;
    const Quat upperTurn = Turn(upperBind, back, elbow - shoulder, pole), lowerTurn = Turn(lowerBind, back, end - elbow, pole);
    const Quat handTurn = Turn(outward, back * -1.0f, fingers, thumb), twistTurn = Turn(lowerBind, back * -1.0f, end - elbow, thumb);
    // Helper joints next to the main ones keep the sleeve from collapsing when an arm twists.
    const Quat clavicleTurn = Global(clavicle->node).q * Inv(clavicle->bindQ);
    SetGlobal(upper->node, { upperTurn * upper->bindQ, shoulder });
    SetGlobal(lower->node, { lowerTurn * lower->bindQ, elbow });
    SetGlobal(wrist->node, { handTurn * wrist->bindQ, end });
    for (int i = 0; i < s->count; i++) {
        const Bone& h = s->bones[i]; Node* parent = h.node->parent;
        if (h.node == upper->node || h.node == lower->node || h.node == wrist->node) continue;
        if (parent == clavicle->node) SetGlobal(h.node, { Halfway(clavicleTurn, upperTurn) * h.bindQ, Global(h.node).p });
        else if (parent == upper->node) SetGlobal(h.node, { upperTurn * h.bindQ, shoulder + Rotate(h.bindP - upper->bindP, upperTurn) });
        else if (parent == lower->node) SetGlobal(h.node, { twistTurn * h.bindQ, elbow + Rotate(h.bindP - lower->bindP, lowerTurn) });
    }
}

static void Pose(Skeleton* s) {
    const Bone *root = Find(s, "Root"), *neck = Find(s, "Neck"), *head = Find(s, "Head");
    if (!root || !neck || !head) { if (available) Log("First person: this model has no usable skeleton"); available = false; return; }
    s_posed = s; s_saved.clear();

    // He stands still while the viewer looks around, and turns along beyond a comfortable angle or when he walks.
    const Mat4& h = s_view.head; Vec3 forward = Cross({ 0, 1, 0 }, h.Row(0));
    const float viewYaw = atan2f(-s_view.rig.m[2][0], -s_view.rig.m[2][2]), off = Wrap(atan2f(forward.x, forward.z) - viewYaw - s_yaw), limit = s_view.moving ? 0 : 0.7f;
    if (fabsf(off) > limit) s_yaw = Wrap(s_yaw + (off - (off > 0 ? limit : -limit)) * (1 - expf(-s_dt * 8)));
    s_dt = 0;
    const float yaw = viewYaw + s_yaw;

    // Bring his neck under the viewer's: down when the viewer ducks, and up when it would be so far below that one looks into his collar.
    const Vec3 at = h.Row(3) + h.Row(1) * -0.14f + h.Row(2) * 0.12f, was = Global(neck->node).p, facing = Rotate({ 0, 0, 1 }, Global(RootOf(s)).q);
    const float turn = (yaw - atan2f(facing.x, facing.z)) / 2;
    const Quat q{ 0, sinf(turn), 0, cosf(turn) };
    const float neckY = std::clamp(was.y, at.y - 0.15f, at.y), lift = neckY - was.y;
    const Xf r = Global(root->node), moved{ q * r.q, Vec3{ at.x, neckY, at.z } + Rotate(r.p - was, q) };
    SetGlobal(root->node, moved);
    // His feet stay on the ground: his legs make up for the difference.
    if (lift > 0) for (auto& leg : { std::pair{ "Knee_L", "Ankle_L" }, std::pair{ "Knee_R", "Ankle_R" } }) {
        const Bone *knee = Find(s, leg.first), *ankle = Find(s, leg.second); if (!knee || !ankle) continue;
        Xf k = Global(knee->node), a = Global(ankle->node); k.p.y -= lift * 0.5f; a.p.y -= lift;
        SetGlobal(knee->node, k); SetGlobal(ankle->node, a);
    }

    for (int i = 0; i < 2; i++) if (s_view.handValid[i]) PoseArm(s, i, s_view.hand[i], yaw);

    s_head.assign(s->count, false);
    for (int i = 0; i < s->count; i++) s_head[i] = Below(s->bones[i].node, head->node);
    s_neck = (Inv(Global(RootOf(s))) * Global(neck->node)).p;
    // Separate objects on his head go out of sight.
    for (int i = 0; i < s->count; i++) if (s_head[i]) for (Node* c = s->bones[i].node->child; c; c = c->next)
        if (c->agent && c->agent != s->agent) { Xf far_ = c->local; far_.p.y -= 10000; SetLocal(c, far_); }
}

static bool IsPlayer(const Skeleton* s) { return s->agent && *(uint64_t*)(s->agent + AGENT_NAME) == s_name; }
static void __fastcall hkAnimate(Skeleton* s, void* x) {
    oAnimate(s, x);                                      // once per frame, returns at once after that
    if (!s_name || !IsPlayer(s)) return;
    s_seen = s;
    if (s_wanted && !s_posed) Pose(s);
}
static Palette* __cdecl hkPalette(PaletteKey* key) {
    Palette* p = oPalette(key); const Skeleton* s = key->skeleton;
    if (!s || s != s_posed || !p || d3d::DrawingShadows()) return p;           // his shadow keeps its head
    struct Group { void* pad; uint32_t count; void* pad2; struct { uint32_t pad[2], bone, pad2; }* bones; };
    const Group& g = (*(Group**)(key->mesh + MESH_GROUPS))[key->group];
    for (uint32_t i = 0; i < std::min(g.count, p->count); i++) {
        uint32_t bone = g.bones[i].bone; if (bone >= s_head.size() || !s_head[bone]) continue;
        Mat4& m = p->matrices[i]; const float tiny = 0.001f;              // not 0: normals must survive
        for (int r = 0; r < 3; r++) m.SetRow(r, m.Row(r) * tiny);
        m.SetRow(3, s_neck + (m.Row(3) - s_neck) * tiny);
    }
    return p;
}

void Begin(const View& view, float dt) {
    static std::string name;
    if (name != view.player) { name = view.player; s_name = Crc(view.player); available = s_installed; s_yaw = 0; s_seen = nullptr; }
    s_view = view; s_dt = dt; s_wanted = available; posed[0] = posed[1] = false;
    // Pose him before anything is drawn: what he holds may come first. If he was not animated since the last frame he may
    // no longer exist; then the first use of his skeleton poses him.
    Skeleton* s = s_seen; s_seen = nullptr;
    if (s_wanted && s) hkAnimate(s, nullptr);
}
void End() {
    for (size_t i = s_saved.size(); i-- > 0;) { s_saved[i].node->local = s_saved[i].local; Invalidate(s_saved[i].node); }
    s_saved.clear(); s_wanted = false; s_posed = nullptr;
}

bool Install(uint8_t* animate, uint8_t* palette) {
    auto hook = [](uint8_t* at, void* to, void** orig) { return at && MH_CreateHook(at, to, orig) == MH_OK && MH_EnableHook(at) == MH_OK; };
    bool ok = animate && palette && hook(animate, (void*)&hkAnimate, (void**)&oAnimate) && hook(palette, (void*)&hkPalette, (void**)&oPalette);
    if (!ok) Log("Skeleton interface not found - no body in first person");
    return s_installed = available = ok;
}
}
