#pragma once

// Cape physics core for the Cape Physics module.
//
// Everything in this header is pure: floats in, floats out, no Bedrock, no
// preloader, no OpenGL. That split is deliberate. The only game-facing part of
// this module is "find the cape vertex array, read it, write it back" (see
// cape_bridge.hpp), and the solver below never needs to know where the floats
// it moves came from. Because of that the whole physics surface is testable on
// a host compiler (tests/cape_physics_test.cpp) with nothing but a device-free
// g++ invocation.
//
// The model is a damped Verlet cloth with position-based distance constraints:
//
//   * each vertex carries a current and a previous position; velocity is the
//     difference (Verlet), which is what makes the cape keep moving after the
//     player stops -- the "swing past and settle" that a lerped-on-top-of-
//     vanilla cape can never reproduce,
//   * gravity, quadratic air drag against the relative flow, ambient wind and
//     a cheap pseudo-noise gust field are integrated as accelerations,
//   * structural / shear / bend distance constraints are relaxed Gauss-Seidel
//     style, so the sheet stays sewn together instead of trailing off into
//     confetti,
//   * the top row is never integrated. It is *read from the game* every tick
//     and used as the pin positions and as the anchor velocity source.
//
// That last point is the reason this module does not need to know Bedrock's
// player model, bone matrices or camera code at all: whatever the game decides
// the shoulder line is doing -- sneaking, sleeping, elytra gliding, riding, a
// third-person camera -- is automatically the cloth's boundary condition, and
// the cape can never detach from the neck.
//
// Coordinate space: the game may keep cape vertices in world space or in
// model-local space (rotated with the player). This solver does not care, as
// long as gravity is expressed in the same basis -- see gravityDirection().

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace capephysics {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { return s != 0.0f ? Vec3{x / s, y / s, z / s} : Vec3{}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }

    float lengthSquared() const { return x * x + y * y + z * z; }
    float length() const { return std::sqrt(lengthSquared()); }

    Vec3 normalized() const {
        const float len = length();
        return len > 1e-6f ? Vec3{x / len, y / len, z / len} : Vec3{0.0f, 0.0f, 0.0f};
    }

    static bool finite(const Vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }
};

inline Vec3 operator*(float s, const Vec3& v) { return v * s; }

// The player body box, in the same basis as the cape vertices. Used only to
// push cloth particles out of the torso so a billowing cape does not clip
// through the player's back.
struct BodyBox {
    Vec3 min{};
    Vec3 max{};

    bool valid() const {
        return max.x > min.x && max.y > min.y && max.z > min.z;
    }

    Vec3 center() const { return (min + max) * 0.5f; }

    BodyBox inflated(float margin) const {
        return {{min.x - margin, min.y - margin, min.z - margin},
                {max.x + margin, max.y + margin, max.z + margin}};
    }
};

struct Params {
    // Downward acceleration in blocks/s^2. Minecraft's own entity gravity is
    // 32 b/s^2 (0.08 blocks/tick^2); a cape looks right slightly below that,
    // because the sheet is also held up by the drag term below.
    float gravity = 22.0f;

    // How hard the air pushes the cloth along with the player's motion. This
    // is the term that makes a sprint fling the cape straight back and a jump
    // make it lift; 0 gives a cape that only ever hangs.
    float airflow = 1.0f;

    // Quadratic drag coefficient applied against the relative flow. Also what
    // stops the cloth from oscillating forever.
    float airDensity = 1.4f;

    // Ambient wind, as an air velocity in blocks/s along windDirection (which
    // the caller keeps normalized). Wind is a velocity, not a force: the drag
    // term below is what turns it into a force, which is why a cape in a storm
    // settles instead of accelerating forever. 0 = dead calm.
    float wind = 0.0f;
    Vec3 windDirection{0.0f, 0.0f, -1.0f};

    // Gust field amplitude and speed. Noise is derived from the vertex index
    // and a clock, so neighbouring vertices push in slightly different
    // directions -- that is the ripple that reads as "cloth".
    float turbulence = 0.45f;
    float gustSpeed = 1.3f;

    // Per-substep velocity retention (1 = frictionless, 0.5 = dead in water).
    float momentum = 0.92f;

    // Constraint relaxation. 1 = rigid sheet, lower = soft/floaty fabric.
    float stiffness = 0.85f;
    int iterations = 3;

    // Hard cap on how far a constrained pair may separate, as a multiple of
    // its rest length. Keeps a runaway vertex from stretching the mesh into a
    // spike even when the solver was fed a huge dt.
    float maxStretch = 1.30f;

    // Safety net, in blocks: how far a vertex may end up from the position the
    // game itself computed for it. If the vertex array was mis-identified, or
    // the gravity basis is wrong, this turns "cape turned inside out" into
    // "cape moved a bit", which is recoverable by eye instead of by reboot.
    float maxDeviation = 1.6f;

    // Push particles out of the body box.
    bool collideWithBody = true;
    float bodyMargin = 0.10f;

    // Fixed physics substep. The module is driven by the game tick (20/s), so
    // without substepping the cloth would be integrated at 20 Hz and look
    // like stop motion.
    float substep = 1.0f / 120.0f;
    int maxSubsteps = 8;

    void clampToSafeRanges() {
        gravity = std::clamp(gravity, 0.0f, 80.0f);
        airflow = std::clamp(airflow, 0.0f, 4.0f);
        airDensity = std::clamp(airDensity, 0.0f, 8.0f);
        wind = std::clamp(wind, 0.0f, 40.0f);
        turbulence = std::clamp(turbulence, 0.0f, 4.0f);
        gustSpeed = std::clamp(gustSpeed, 0.05f, 8.0f);
        momentum = std::clamp(momentum, 0.30f, 1.0f);
        stiffness = std::clamp(stiffness, 0.05f, 1.0f);
        iterations = std::clamp(iterations, 1, 8);
        maxStretch = std::max(1.0f, std::min(maxStretch, 4.0f));
        maxDeviation = std::max(0.05f, std::min(maxDeviation, 8.0f));
        bodyMargin = std::clamp(bodyMargin, 0.0f, 1.0f);
        substep = std::max(1.0f / 480.0f, std::min(substep, 1.0f / 20.0f));
        maxSubsteps = std::clamp(maxSubsteps, 1, 16);
        if (!(windDirection.lengthSquared() > 1e-6f)) windDirection = {0.0f, 0.0f, -1.0f};
        else windDirection = windDirection.normalized();
    }
};

// Which basis the vertex array lives in. See the note at the top of the file:
// the cloth itself is basis-agnostic, only gravity needs to know.
enum class Space : std::uint8_t {
    Unknown = 0,
    World = 1, // vertex positions sit on top of the actor's world position
    Model = 2, // positions are local to the model origin and rotate with it
};

// Row/column ordering of the vertex array, as far as it could be inferred from
// the array itself (see inferTopology).
enum class Topology : std::uint8_t {
    None = 0,
    RowMajor = 1,    // index = row * columns + column, row 0 = pinned shoulder line
    ColumnMajor = 2, // index = column * rows + row, first `columns` = pinned line
    Cloud = 3,       // unknown ordering: every vertex becomes a rigid pendulum
                     // around the shoulder line instead of a mesh
};

// ---------------------------------------------------------------------------
// Pure helpers, exercised directly by the host test.
// ---------------------------------------------------------------------------

// Unit "down" expressed in the vertex array's basis. In world space that is
// simply -Y. In model-local space the sheet is rotated by the player's yaw, so
// gravity has to be rotated back by -yaw or the cape sags sideways.
inline Vec3 gravityDirection(Space space, float yawDegrees) {
    if (space != Space::Model) return {0.0f, -1.0f, 0.0f};
    const float rad = yawDegrees * (3.14159265358979f / 180.0f);
    // Rotation about +Y by -yaw of (0,-1,0). Bedrock stores yaw so that this
    // is the inverse of the model rotation; if a future build flips the sign,
    // the visible failure mode is a cape that leans, and the module exposes a
    // "invert local gravity" switch rather than requiring a rebuild.
    return Vec3{-std::sin(rad), -1.0f, std::cos(rad)}.normalized();
}

// The sewn-to-the-model row, as a mask: 1 for every vertex that shares the
// highest Y in the array. Bedrock's cape hangs from a horizontal shoulder
// line, so at discovery time -- before any wind has lifted anything -- the
// top-Y cluster is exactly that line.
//
// The pinned set is only derived once per cloth (see Cloth::build): the vertex
// indices inside the array are stable, so a cape later blown horizontal by a
// gust keeps the pins it was given instead of having its whole body declared
// immovable. That is what lets the rule below be naive.
inline std::vector<char> pinnedMask(const Vec3* vertices, std::size_t count) {
    std::vector<char> mask(vertices && count ? count : 0, 0);
    if (!vertices || count == 0) return mask;
    float maxY = vertices[0].y;
    for (std::size_t i = 1; i < count; ++i) maxY = std::max(maxY, vertices[i].y);
    // 1/50th of a block: the shoulder line is generated from one bone height,
    // so its vertices agree to floating-point noise, not to a tolerance.
    constexpr float kPinEpsilon = 0.02f;
    for (std::size_t i = 0; i < count; ++i) {
        mask[i] = vertices[i].y >= maxY - kPinEpsilon ? 1 : 0;
    }
    return mask;
}

inline int countPinned(const std::vector<char>& mask) {
    int total = 0;
    for (char value : mask) total += value ? 1 : 0;
    return total;
}

// Same rule as pinnedMask, plus a shape check: returns the number of pinned
// vertices, or -1 when the run of floats does not look like a cape at all
// (which the caller must treat as "not a cape buffer").
inline int detectPinnedRow(const Vec3* vertices, std::size_t count, int maxColumns) {
    if (!vertices || count < 4 || count > 8192) return -1;
    const std::vector<char> mask = pinnedMask(vertices, count);
    const int pinned = countPinned(mask);
    if (pinned < 2 || pinned > maxColumns) return -1;

    float minX = 1e30f;
    float maxX = -1e30f;
    float minZ = 1e30f;
    float maxZ = -1e30f;
    for (std::size_t i = 0; i < count; ++i) {
        if (!mask[i]) continue;
        minX = std::min(minX, vertices[i].x);
        maxX = std::max(maxX, vertices[i].x);
        minZ = std::min(minZ, vertices[i].z);
        maxZ = std::max(maxZ, vertices[i].z);
    }
    // A cape shoulder line is about ten pixels wide (half a block) and is a
    // line, not a blob: reject anything whose horizontal spread is absurd.
    const float spread = std::sqrt((maxX - minX) * (maxX - minX) + (maxZ - minZ) * (maxZ - minZ));
    if (!(spread > 0.05f && spread < 3.0f)) return -1;
    return pinned;
}

// Decides whether the array is row-major, column-major, or unordered, purely
// from geometry. A grid is only accepted when both a horizontal step (along the
// pinned line) and a vertical step (down a column) exist, are of comparable
// size, and the second row starts where the ordering claims it does.
inline Topology inferTopology(const Vec3* vertices, std::size_t count, int columns, float& spacingOut) {
    spacingOut = 0.0f;
    if (columns < 2 || count % static_cast<std::size_t>(columns) != 0) return Topology::Cloud;
    const int rows = static_cast<int>(count) / columns;
    if (rows < 2) return Topology::Cloud;

    auto tryOrder = [&](bool rowMajor) {
        const int colCount = rowMajor ? columns : rows;
        const int rowCount = rowMajor ? rows : columns;
        if (colCount < 2 || rowCount < 2) return -1.0f;
        auto index = [&](int r, int c) {
            return static_cast<std::size_t>(rowMajor ? r * colCount + c : c * rowCount + r);
        };
        // Horizontal step along the pinned line: row 0, columns 0..n.
        float horizontal = 0.0f;
        int samples = 0;
        for (int c = 0; c + 1 < colCount; ++c) {
            horizontal += (vertices[index(0, c + 1)] - vertices[index(0, c)]).length();
            ++samples;
        }
        if (!samples) return -1.0f;
        horizontal /= static_cast<float>(samples);

        // Vertical step: same column, next row. Must exist for every column,
        // otherwise the ordering guess is wrong for at least part of the mesh.
        float vertical = 0.0f;
        for (int c = 0; c < colCount; ++c) {
            const float d = (vertices[index(1, c)] - vertices[index(0, c)]).length();
            if (!(d > 0.001f)) return -1.0f;
            vertical += d;
        }
        vertical /= static_cast<float>(colCount);

        if (!(horizontal > 0.001f && vertical > 0.001f)) return -1.0f;
        // A cape mesh is roughly square in UV space; a wrong ordering produces
        // one huge and one tiny step, so require the two to be in the same
        // ballpark.
        const float ratio = horizontal > vertical ? horizontal / vertical : vertical / horizontal;
        if (ratio > 4.0f) return -1.0f;
        return 0.5f * (horizontal + vertical);
    };

    const float rowMajorSpacing = tryOrder(true);
    const float columnMajorSpacing = tryOrder(false);
    if (rowMajorSpacing > 0.0f && rowMajorSpacing <= columnMajorSpacing) {
        spacingOut = rowMajorSpacing;
        return Topology::RowMajor;
    }
    if (columnMajorSpacing > 0.0f) {
        spacingOut = columnMajorSpacing;
        return Topology::ColumnMajor;
    }
    return Topology::Cloud;
}

// Push a particle out of an axis-aligned box along its smallest penetration
// axis. Returns true when the point moved.
inline bool pushOutOfBox(const BodyBox& box, Vec3& point) {
    if (point.x <= box.min.x || point.x >= box.max.x ||
        point.y <= box.min.y || point.y >= box.max.y ||
        point.z <= box.min.z || point.z >= box.max.z) {
        return false;
    }
    const float toMinX = point.x - box.min.x;
    const float toMaxX = box.max.x - point.x;
    const float toMinY = point.y - box.min.y;
    const float toMaxY = box.max.y - point.y;
    const float toMinZ = point.z - box.min.z;
    const float toMaxZ = box.max.z - point.z;

    float best = toMinX;
    int axis = 0;
    int sign = -1;
    auto consider = [&](float value, int axisIndex, int signValue) {
        if (value < best) { best = value; axis = axisIndex; sign = signValue; }
    };
    consider(toMaxX, 0, +1);
    consider(toMinY, 1, -1);
    consider(toMaxY, 1, +1);
    consider(toMinZ, 2, -1);
    consider(toMaxZ, 2, +1);

    switch (axis) {
    case 0: point.x = sign < 0 ? box.min.x : box.max.x; break;
    case 1: point.y = sign < 0 ? box.min.y : box.max.y; break;
    default: point.z = sign < 0 ? box.min.z : box.max.z; break;
    }
    return true;
}

// Cheap deterministic gust field. Two out-of-phase sines per axis, decorrelated
// by the particle index; not physically correct, but it produces the travelling
// ripple a cape needs, it costs nothing, and it never diverges.
inline Vec3 gust(float clock, int index, float amplitude) {
    if (amplitude <= 0.0f) return {};
    const float i = static_cast<float>(index) * 0.6180339887f;
    const float a = clock * 2.1f + i * 3.7f;
    const float b = clock * 1.3f - i * 2.1f;
    return {
        std::sin(a) * std::cos(b * 0.7f) * amplitude,
        std::sin(b * 1.7f + 1.3f) * amplitude * 0.45f,
        std::cos(a * 0.9f + 0.5f) * amplitude,
    };
}

// Decides, from the movement correlation alone, whether the vertex array is in
// world space or in model-local space. Nothing else can tell the two apart
// reliably: a cape at the world origin and a cape in a rotated model both sit a
// block or two from the actor's feet, so any single-frame geometric test is a
// coin flip. What does differ is whether the vertices travel with the actor when
// the actor travels.
//
// Feed it the anchor centroid read from the buffer and the actor position, once
// per update. It votes over several frames and only reports a verdict it is
// confident in; while the answer is Unknown the caller must not write anything,
// which is what makes an unusual camera (or an unloaded chunk where the player
// teleports every tick) degrade into "cape looks vanilla" instead of "cape
// exploded".
class SpaceTracker {
public:
    // Minimum per-tick actor movement that carries information, in blocks.
    static constexpr float kMinMovement = 0.35f;
    // Votes needed before a verdict is trusted.
    static constexpr int kVotesToDecide = 4;

    void update(Vec3 anchorCentroid, Vec3 actorPosition) {
        const Vec3 actorDelta = actorPosition - mLastActor;
        const Vec3 anchorDelta = anchorCentroid - mLastAnchor;
        const float actorMoved = actorDelta.length();

        if (mHasPrevious && actorMoved > kMinMovement) {
            const float residual = (anchorDelta - actorDelta).length();
            if (residual < actorMoved * 0.45f) {
                ++mWorldVotes;
                mModelVotes = 0;
            } else if (anchorDelta.length() < actorMoved * 0.35f) {
                ++mModelVotes;
                mWorldVotes = 0;
            }
            if (mWorldVotes >= kVotesToDecide) mSpace = Space::World;
            else if (mModelVotes >= kVotesToDecide) mSpace = Space::Model;
        }

        mLastActor = actorPosition;
        mLastAnchor = anchorCentroid;
        mHasPrevious = true;
    }

    Space space() const { return mSpace; }
    int worldVotes() const { return mWorldVotes; }
    int modelVotes() const { return mModelVotes; }

    void setSpace(Space value) { mSpace = value; }

    void reset() { *this = SpaceTracker{}; }

private:
    Vec3 mLastActor{};
    Vec3 mLastAnchor{};
    bool mHasPrevious = false;
    int mWorldVotes = 0;
    int mModelVotes = 0;
    Space mSpace = Space::Unknown;
};

// ---------------------------------------------------------------------------
// The cloth
// ---------------------------------------------------------------------------

class Cloth {
public:
    struct Particle {
        Vec3 position{};
        Vec3 previous{};
        Vec3 reference{}; // the game's own position for this vertex, deviation anchor
        float invMass = 1.0f;
    };

    struct Constraint {
        std::uint32_t a = 0;
        std::uint32_t b = 0;
        float rest = 0.0f;
        float weight = 1.0f; // structural 1.0, shear 0.7, bend 0.35
    };

    Cloth() = default;

    void clear() {
        mParticles.clear();
        mConstraints.clear();
        mPinned.clear();
        mValid = false;
        mColumns = 0;
        mRows = 0;
        mSpacing = 0.0f;
        mClock = 0.0f;
        mAnchorVelocity = {};
        mHasAnchor = false;
        mCloudOffsets.clear();
        mHasCloudAnchor = false;
    }

    bool valid() const { return mValid; }
    std::size_t count() const { return mParticles.size(); }
    Topology topology() const { return mTopology; }
    int columns() const { return mColumns; }
    int rows() const { return mRows; }
    float spacing() const { return mSpacing; }
    const std::vector<char>& pinned() const { return mPinned; }
    const std::vector<Particle>& particles() const { return mParticles; }
    std::vector<Particle>& particles() { return mParticles; }
    Vec3 anchorVelocity() const { return mAnchorVelocity; }

    // Builds the rest state from the game's current vertex positions. `pinned`
    // must be 1 for the shoulder line (which is then not simulated) and may be
    // empty for "nothing is pinned yet".
    bool build(const Vec3* vertices,
               std::size_t count,
               const std::vector<char>& pinned,
               Topology topology,
               int columns,
               int rows,
               float spacing = 0.0f) {
        if (!vertices || count < 4 || count > 8192) return false;
        if (pinned.size() != count) return false;
        if (topology == Topology::None) return false;

        mParticles.assign(count, Particle{});
        mPinned = pinned;
        mTopology = topology;
        mColumns = std::max(0, columns);
        mRows = std::max(0, rows);
        mSpacing = std::max(0.0f, spacing);
        mConstraints.clear();

        for (std::size_t i = 0; i < count; ++i) {
            if (!Vec3::finite(vertices[i])) return false;
            mParticles[i].position = vertices[i];
            mParticles[i].previous = vertices[i];
            mParticles[i].reference = vertices[i];
            mParticles[i].invMass = mPinned[i] ? 0.0f : 1.0f;
        }

        switch (mTopology) {
        case Topology::RowMajor:
        case Topology::ColumnMajor:
            buildMeshConstraints(mColumns, mRows, mTopology == Topology::RowMajor);
            break;
        case Topology::Cloud:
        default:
            buildCloudConstraints();
            break;
        }

        // Nothing pinned would let the whole sheet fly away; refuse rather than
        // silently animate a detached cape.
        int pinnedCount = 0;
        for (char p : mPinned) pinnedCount += p ? 1 : 0;
        if (pinnedCount == 0) return false;

        mValid = true;
        mHasAnchor = false;
        mAnchorVelocity = {};
        mFrameAnchor = {};
        return true;
    }

    // Advances the cloth by dt seconds.
    //
    //   gameVertices  the array as the game wrote it this tick: doubles as the
    //                 pin targets and as the deviation reference
    //   body          the player box to collide with (may be invalid)
    //   gravityDir    unit "down" in this basis, see gravityDirection()
    void step(float dt,
              const Params& params,
              const Vec3* gameVertices,
              std::size_t gameCount,
              const BodyBox& body,
              const Vec3& gravityDir) {
        if (!mValid || dt <= 0.0f) return;
        mMaxDeviation = std::max(0.0f, params.maxDeviation);
        const std::size_t count = mParticles.size();
        if (gameVertices && gameCount == count) {
            for (std::size_t i = 0; i < count; ++i) mParticles[i].reference = gameVertices[i];
        }

        // Anchor velocity from the pinned line's own movement, low-passed. This
        // is the player's motion as seen *in the vertex basis*, so running,
        // falling and teleporting all need no special casing (a teleport shows
        // up as a single huge delta, which the clamp below absorbs).
        Vec3 centroidNow{};
        int centroidCount = 0;
        if (gameVertices && gameCount == count) {
            for (std::size_t i = 0; i < count; ++i) {
                if (!mPinned[i]) continue;
                centroidNow += gameVertices[i];
                ++centroidCount;
            }
        }
        if (centroidCount > 0) {
            centroidNow = centroidNow * (1.0f / static_cast<float>(centroidCount));
            mFrameAnchor = centroidNow;
            if (mHasAnchor && dt > 1e-5f) {
                Vec3 raw = (centroidNow - mAnchorPosition) * (1.0f / dt);
                const float speed = raw.length();
                // A teleport or a dimension change moves the anchor by thousands
                // of blocks in one tick. Capping it keeps the cloth from being
                // launched, and 60 b/s is already far past any real player speed.
                if (speed > 60.0f) raw = raw * (60.0f / speed);
                mAnchorVelocity = mAnchorVelocity * 0.35f + raw * 0.65f;
            }
            mAnchorPosition = centroidNow;
            mHasAnchor = true;
        }

        const int substeps = std::clamp(static_cast<int>(dt / params.substep), 1, params.maxSubsteps);
        const float h = dt / static_cast<float>(substeps);
        for (int s = 0; s < substeps; ++s) {
            mClock += h;
            integrate(h, params, gravityDir);
            for (int it = 0; it < params.iterations; ++it) {
                solveConstraints(params);
            }
            if (params.collideWithBody && body.valid()) collide(body.inflated(params.bodyMargin));
            applyPins(gameVertices, gameCount);
        }
        sanitize();
    }

    // The positions to write back. Pinned vertices are included untouched so the
    // caller can hand the whole array over; the caller must still refuse to
    // write anything non-finite.
    const std::vector<Particle>& result() const { return mParticles; }

private:
    void buildMeshConstraints(int columns, int rows, bool rowMajor) {
        auto index = [columns, rows, rowMajor](int r, int c) {
            return rowMajor ? static_cast<std::uint32_t>(r * columns + c)
                            : static_cast<std::uint32_t>(c * rows + r);
        };
        auto add = [&](int r0, int c0, int r1, int c1, float weight) {
            if (r0 < 0 || c0 < 0 || r1 < 0 || c1 < 0 || r0 >= rows || c0 >= columns || r1 >= rows || c1 >= columns) return;
            const std::uint32_t a = index(r0, c0);
            const std::uint32_t b = index(r1, c1);
            if (a >= mParticles.size() || b >= mParticles.size()) return;
            Constraint c{};
            c.a = a;
            c.b = b;
            c.rest = (mParticles[b].position - mParticles[a].position).length();
            c.weight = weight;
            if (c.rest < 1e-4f) return; // degenerate: two coincident vertices
            mConstraints.push_back(c);
        };

        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < columns; ++c) {
                add(r, c, r, c + 1, 1.0f);       // structural: across
                add(r, c, r + 1, c, 1.0f);       // structural: down
                add(r, c, r + 1, c + 1, 0.7f);   // shear
                add(r, c, r + 1, c - 1, 0.7f);   // shear
                add(r, c, r, c + 2, 0.35f);      // bend: keeps the hem from folding
                add(r, c, r + 2, c, 0.35f);      // bend
            }
        }
    }

    // Fallback when the array ordering could not be read: each vertex is held at
    // a fixed distance and offset from the shoulder line, so the sheet still
    // swings, lags and flutters -- it just shears against nothing. This is the
    // mode that keeps the module working on a build whose vertex ordering is not
    // a plain grid, and it degrades the cape to "sways as one piece" rather than
    // to "torn mesh".
    void buildCloudConstraints() {
        Vec3 anchor{};
        int anchorCount = 0;
        for (std::size_t i = 0; i < mParticles.size(); ++i) {
            if (!mPinned[i]) continue;
            anchor += mParticles[i].position;
            ++anchorCount;
        }
        if (anchorCount == 0) return;
        anchor = anchor * (1.0f / static_cast<float>(anchorCount));
        mCloudOffsets.clear();
        for (std::size_t i = 0; i < mParticles.size(); ++i) {
            if (mPinned[i]) continue;
            const Vec3 offset = mParticles[i].position - anchor;
            Constraint c{};
            c.a = 0;
            c.b = static_cast<std::uint32_t>(i);
            c.rest = offset.length();
            c.weight = 0.9f;
            if (c.rest < 1e-4f) continue;
            mConstraints.push_back(c);
            mCloudOffsets.push_back(offset);
        }
        mHasCloudAnchor = !mCloudOffsets.empty();
    }

    void integrate(float h, const Params& params, const Vec3& gravityDir) {
        const Vec3 airVelocity = mAnchorVelocity * params.airflow +
                                 params.windDirection * params.wind;
        const float h2 = h * h;
        for (std::size_t i = 0; i < mParticles.size(); ++i) {
            Particle& p = mParticles[i];
            if (p.invMass <= 0.0f) continue;

            Vec3 velocity = (p.position - p.previous) / h;

            // Quadratic drag against the relative flow: the air is assumed to
            // move with the player (that is the airflow term) plus the ambient
            // wind, so a sprint's backward push and a jump's upward push both
            // come out of one expression.
            const Vec3 relative = airVelocity - velocity;
            const Vec3 drag = relative * (params.airDensity * relative.length());

            Vec3 accel = gravityDir * params.gravity + drag +
                         gust(mClock * params.gustSpeed, static_cast<int>(i), params.turbulence);

            const Vec3 next = p.position + velocity * params.momentum * h + accel * h2;
            p.previous = p.position;
            p.position = next;
        }
    }

    void solveConstraints(const Params& params) {
        for (const Constraint& c : mConstraints) {
            Particle& pa = mParticles[c.a];
            Particle& pb = mParticles[c.b];
            Vec3 delta = pb.position - pa.position;
            float distance = delta.length();
            if (!(distance > 1e-6f)) continue;
            float error = distance - c.rest;

            // Distance constraints are one-sided for the bend set: fabric is
            // weak against stretching but folds freely, so only over-stretch is
            // corrected hard, and only past maxStretch is corrected at all when
            // the constraint is a soft one.
            if (error < 0.0f && c.weight < 1.0f) continue;

            const float limit = c.rest * params.maxStretch;
            if (distance > limit) error = distance - limit;

            const float correction = (error / distance) * params.stiffness * c.weight;
            const float total = pa.invMass + pb.invMass;
            if (total <= 0.0f) continue;
            const Vec3 shift = delta * correction;
            pa.position += shift * (pa.invMass / total);
            pb.position -= shift * (pb.invMass / total);
        }

        if (mHasCloudAnchor && mTopology == Topology::Cloud) {
            for (std::size_t k = 0; k < mCloudOffsets.size() && k < mConstraints.size(); ++k) {
                const Constraint& c = mConstraints[k];
                Particle& p = mParticles[c.b];
                if (p.invMass <= 0.0f) continue;

                // Pull toward where this vertex would be if the sheet had merely
                // followed the shoulder line, then enforce the distance window
                // around it. The pull is what makes a cloud-mode cape lag behind
                // and swing back; the window is what stops it folding through.
                const Vec3 target = mFrameAnchor + mCloudOffsets[k];
                p.position += (target - p.position) * (0.5f * params.stiffness);

                Vec3 delta = p.position - mFrameAnchor;
                const float distance = delta.length();
                if (!(distance > 1e-6f)) continue;
                const float minRest = c.rest * 0.90f;
                const float maxRest = c.rest * 1.05f;
                if (distance > maxRest) p.position = mFrameAnchor + delta * (maxRest / distance);
                else if (distance < minRest) p.position = mFrameAnchor + delta * (minRest / distance);
            }
        }
    }

    void collide(const BodyBox& body) {
        for (Particle& p : mParticles) {
            if (p.invMass <= 0.0f) continue;
            pushOutOfBox(body, p.position);
        }
    }

    void applyPins(const Vec3* gameVertices, std::size_t gameCount) {
        if (!gameVertices || gameCount != mParticles.size()) return;
        for (std::size_t i = 0; i < mParticles.size(); ++i) {
            if (!mPinned[i]) continue;
            // The game owns the shoulder line: adopt its value verbatim (both
            // current and previous, so Verlet velocity stays zero and the
            // vertices do not ring).
            mParticles[i].position = gameVertices[i];
            mParticles[i].previous = gameVertices[i];
        }
    }

    // Last line of defence before anything is handed to the game: no NaNs, no
    // infinities, and no vertex further from where the game left it than the
    // user's max-deviation setting allows.
    void sanitize() {
        const float maxDeviation = mMaxDeviation;
        for (Particle& p : mParticles) {
            if (!Vec3::finite(p.position) || !Vec3::finite(p.previous)) {
                p.position = p.reference;
                p.previous = p.reference;
                if (!Vec3::finite(p.position)) p.position = p.reference = {};
                continue;
            }
            const Vec3 offset = p.position - p.reference;
            const float distance = offset.length();
            if (maxDeviation > 0.0f && distance > maxDeviation) {
                const Vec3 clamped = p.reference + offset * (maxDeviation / distance);
                // Move the previous position by the same amount, so clamping
                // costs the vertex its overshoot but not its momentum. Zeroing
                // the velocity here would make the cape stick to the clamp like
                // it had dried there.
                p.previous += clamped - p.position;
                p.position = clamped;
            }
        }
    }

public:
    // Set by the module from its config; kept here so sanitize() can enforce it
    // inside the solver rather than trusting every caller to clamp.
    void setMaxDeviation(float value) { mMaxDeviation = std::max(0.0f, value); }

private:
    std::vector<Particle> mParticles;
    std::vector<Constraint> mConstraints;
    std::vector<char> mPinned;
    Topology mTopology = Topology::None;
    int mColumns = 0;
    int mRows = 0;
    float mSpacing = 0.0f;
    bool mValid = false;

    Vec3 mAnchorPosition{};
    Vec3 mAnchorVelocity{};
    bool mHasAnchor = false;

    // The shoulder line as of the current step, and each cloud-mode vertex's
    // offset from it. Both move together, which is the whole point: the cape has
    // to follow the player, not stay where it was built.
    Vec3 mFrameAnchor{};
    std::vector<Vec3> mCloudOffsets;
    bool mHasCloudAnchor = false;

    float mClock = 0.0f;
    float mMaxDeviation = 1.6f;
};

// Presets, so the menu offers something people can reason about instead of
// fourteen sliders. `Custom` leaves every value to the user.
struct Preset {
    const char* name;
    float gravity;
    float airflow;
    float airDensity;
    float wind;
    float turbulence;
    float stiffness;
    float momentum;
};

inline constexpr Preset kPresets[] = {
    {"Calm",    18.0f, 0.70f, 1.3f, 0.5f,  0.15f, 0.92f, 0.90f},
    {"Flowing", 22.0f, 1.00f, 1.4f, 1.5f,  0.45f, 0.85f, 0.92f},
    {"Windy",   20.0f, 1.30f, 1.2f, 6.0f,  0.90f, 0.80f, 0.95f},
    {"Stormy",  16.0f, 1.70f, 1.0f, 14.0f, 1.80f, 0.70f, 0.97f},
};

inline const Preset* findPreset(const std::string& name) {
    for (const Preset& preset : kPresets) {
        if (name == preset.name) return &preset;
    }
    return nullptr;
}

} // namespace capephysics
