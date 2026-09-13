#pragma once

// Verlet cloth solver for the Cape Physics module.
//
// The cape is a grid of particles whose top row is pinned to the owner's
// shoulders. Every step the free particles are integrated with Verlet and then
// pulled back towards the grid's rest lengths by a few constraint passes.
//
// Two decisions make this hold up in a game rather than in a demo:
//
//   * Positions are stored RELATIVE TO THE COLLAR (the centre of the pinned top
//     edge) and the collar's world position is tracked separately. A cloth that
//     stored world positions would have to absorb the owner's movement through
//     its constraints, and tension only propagates a few cells per pass -- so a
//     player in free fall outruns the solver and the cape stretches into a
//     rubber band. Factoring the collar out means the owner can move at any
//     speed and the internal shape is untouched. The owner's velocity is handed
//     in as ClothFrame::anchorVelocity, which is what the air drag acts on, so
//     the cape still streams behind a sprint and flies up on a fall.
//
//   * Integration runs on fixed sub-steps with a bounded per-step displacement,
//     so a frame-rate dip or a two-second freeze costs accuracy, never
//     stability.
//
// Header-only and free of preloader/game symbols -- Vec3 is the vendored SDK's
// plain-old-data vector -- so host tests can drive it without a device.

#include <bedrocktools/sdk/Types.hpp>

#include <cmath>
#include <cstddef>
#include <vector>

namespace cape {

using bedrocktools::sdk::Vec3;

inline Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 mul(const Vec3& a, float scale) { return {a.x * scale, a.y * scale, a.z * scale}; }
inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float length(const Vec3& a) { return std::sqrt(dot(a, a)); }

// Everything the caller decides per frame. The solver itself holds no policy
// (no gravity constant, no idea what a cape is), which keeps it testable.
struct ClothFrame {
    // Wall-clock seconds since the previous call; the solver sub-steps it.
    float dt = 0.0f;
    // The collar's world velocity in blocks/s. The cloth is simulated in the
    // collar's frame, so this is the only place the owner's movement enters --
    // and it enters through the air drag, which is what makes the cape trail.
    Vec3 anchorVelocity{};
    // Acceleration added to every free particle on top of gravity, used for
    // gusts. Positive y lifts the cape.
    Vec3 wind{};
    // Amplitude, in blocks/s^2, of a breeze that varies from particle to
    // particle and over time, pushed along flutterDir. A single shared wind
    // vector makes the cape swing like a rigid banner -- under a steady force a
    // hanging cloth is a straight line -- so this is what turns it into
    // rippling cloth.
    float flutter = 0.0f;
    Vec3 flutterDir{0.0f, 0.0f, 1.0f};
    // Air drag in 1/s, applied against each particle's velocity relative to
    // still air.
    float drag = 1.6f;
    // Downward acceleration in blocks/s^2.
    float gravity = 14.0f;
    // Fraction of the previous step's velocity that survives (0..1).
    float damping = 0.985f;
    // Constraint relaxation passes per sub-step. More passes = stiffer cloth.
    int iterations = 5;
    // Clamp on the cloth's INTERNAL speed in blocks/s. The collar's own speed
    // is deliberately not limited here; this only stops the solver from
    // amplifying its own error after a bad frame.
    float maxRelativeSpeed = 20.0f;

    // The owner's body, approximated as a vertical cylinder in world space.
    // Keeps the cape from folding through the torso, which is the artifact
    // players notice first. Disabled when radius <= 0.
    struct Body {
        float x = 0.0f;
        float z = 0.0f;
        float radius = 0.0f;
        float minY = 0.0f;
        float maxY = 0.0f;
    } body{};

    // World Y the cloth may not sink below (the ground the owner stands on).
    float floorY = -1.0e30f;
};

class Cloth {
public:
    struct Particle {
        Vec3 pos{};
        Vec3 prev{};
    };

    // Rebuilds the grid. columns run across the back, rows run down it.
    void resize(int columns, int rows, float width, float length) {
        mColumns = columns < 2 ? 2 : columns;
        mRows = rows < 2 ? 2 : rows;
        mRestX = width / static_cast<float>(mColumns - 1);
        mRestY = length / static_cast<float>(mRows - 1);
        mRestDiagonal = std::sqrt(mRestX * mRestX + mRestY * mRestY);
        mParticles.assign(static_cast<std::size_t>(mColumns) * mRows, Particle{});
        mAccumulator = 0.0f;
        mPhase = 0.0f;
        mCollar = Vec3{};
        mSeeded = false;
    }

    bool valid() const noexcept { return mColumns >= 2 && mRows >= 2; }
    bool seeded() const noexcept { return mSeeded; }
    int columns() const noexcept { return mColumns; }
    int rows() const noexcept { return mRows; }
    std::size_t particleCount() const noexcept { return mParticles.size(); }

    std::size_t indexOf(int column, int row) const noexcept {
        return static_cast<std::size_t>(row) * static_cast<std::size_t>(mColumns) +
               static_cast<std::size_t>(column);
    }

    // Position relative to the collar -- what the solver works in.
    const Vec3& relativeAt(int column, int row) const {
        return mParticles[indexOf(column, row)].pos;
    }

    // Position in the world -- what the renderer draws and what the body
    // collision is measured against.
    Vec3 worldAt(int column, int row) const {
        return add(mParticles[indexOf(column, row)].pos, mCollar);
    }

    const Vec3& collar() const noexcept { return mCollar; }
    const std::vector<Particle>& particles() const noexcept { return mParticles; }

    // The top row is pinned: those particles are placed by the caller and the
    // integrator never moves them, so the cape stays on the shoulders while the
    // rest of it swings.
    bool isPinned(int row) const noexcept { return row == 0; }

    // Places the top edge from its two world-space corners. Every other top-row
    // particle is interpolated between them, so the edge follows the shoulders
    // even when the owner turns.
    void pinTopRow(const Vec3& left, const Vec3& right) {
        if (!valid()) return;
        mCollar = mul(add(left, right), 0.5f);
        const float span = static_cast<float>(mColumns - 1);
        for (int column = 0; column < mColumns; ++column) {
            const float t = static_cast<float>(column) / span;
            const Vec3 world = add(left, mul(sub(right, left), t));
            Particle& particle = mParticles[indexOf(column, 0)];
            particle.pos = sub(world, mCollar);
            // Pinned particles have no velocity of their own; keeping prev ==
            // pos stops the first free row from inheriting a teleport.
            particle.prev = particle.pos;
        }
    }

    // Rebuilds the whole grid hanging straight down from the top edge. Used the
    // first time a cape is seen and after a teleport, where simulating the
    // in-between frames would just smear the cloth across the world.
    void resetFromTopRow(const Vec3& left, const Vec3& right) {
        if (!valid()) return;
        pinTopRow(left, right);
        const Vec3 down{0.0f, -mRestY, 0.0f};
        for (int row = 1; row < mRows; ++row) {
            for (int column = 0; column < mColumns; ++column) {
                Particle& particle = mParticles[indexOf(column, row)];
                const Vec3 target = add(relativeAt(column, row - 1), down);
                particle.pos = target;
                particle.prev = target;
            }
        }
        mSeeded = true;
    }

    void advance(const ClothFrame& frame) {
        if (!valid() || !mSeeded) return;
        if (!(frame.dt > 0.0f)) return;

        // The flutter phase advances with simulated time, not with the frame
        // count, so the ripple keeps the same speed at 30 and at 120 fps.
        mPhase += frame.dt;

        // Time is dropped, never accumulated without bound: after a long freeze
        // the cape is better off resuming from where it hangs than replaying
        // seconds of physics in one frame.
        float remaining = frame.dt;
        const float budget = kFixedStep * static_cast<float>(kMaxSubsteps);
        if (remaining > budget) remaining = budget;
        mAccumulator += remaining;

        int steps = 0;
        while (mAccumulator >= kFixedStep && steps < kMaxSubsteps) {
            integrate(kFixedStep, frame);
            const int iterations = frame.iterations < 1 ? 1 : frame.iterations;
            for (int pass = 0; pass < iterations; ++pass) satisfyConstraints();
            applyCollisions(frame);
            mAccumulator -= kFixedStep;
            ++steps;
        }
    }

private:
    static constexpr float kFixedStep = 1.0f / 60.0f;
    static constexpr int kMaxSubsteps = 4;
    // Upper bound for the drag acceleration: a player in free fall reaches
    // speeds where an unbounded drag would fold the cape over itself.
    static constexpr float kMaxDragAccel = 60.0f;

    void integrate(float step, const ClothFrame& frame) {
        const float stepSquared = step * step;
        const float inverseStep = step > 0.0f ? 1.0f / step : 0.0f;
        const float maxDisplacement =
            frame.maxRelativeSpeed > 0.0f ? frame.maxRelativeSpeed * step : 0.0f;
        const float drag = frame.drag > 0.0f ? frame.drag : 0.0f;

        for (int row = 0; row < mRows; ++row) {
            for (int column = 0; column < mColumns; ++column) {
                Particle& particle = mParticles[indexOf(column, row)];
                if (isPinned(row)) continue;

                Vec3 relativeVelocity = sub(particle.pos, particle.prev);
                if (maxDisplacement > 0.0f) {
                    const float speed = length(relativeVelocity);
                    if (speed > maxDisplacement) {
                        relativeVelocity = mul(relativeVelocity, maxDisplacement / speed);
                    }
                }
                relativeVelocity = mul(relativeVelocity, frame.damping);

                Vec3 acceleration{frame.wind.x, frame.wind.y - frame.gravity, frame.wind.z};

                if (frame.flutter > 0.0f) {
                    // Two out-of-phase sines per particle: cheap, deterministic
                    // and uncorrelated enough between neighbours that adjacent
                    // cells push against each other, which is what a fold is.
                    const float first = std::sin(mPhase * 7.3f + static_cast<float>(row) * 1.7f +
                                                 static_cast<float>(column) * 2.9f);
                    const float second = std::sin(mPhase * 5.1f + static_cast<float>(row) * 3.1f -
                                                  static_cast<float>(column) * 1.3f);
                    const float amount = frame.flutter * (first * 0.6f + second * 0.4f);
                    acceleration = add(acceleration, mul(frame.flutterDir, amount));
                }

                if (drag > 0.0f) {
                    // The air is still, so what matters is the particle's world
                    // velocity: its own motion plus the collar carrying it.
                    const Vec3 worldVelocity =
                        add(mul(relativeVelocity, inverseStep), frame.anchorVelocity);
                    Vec3 dragAccel = mul(worldVelocity, -drag);
                    const float dragLength = length(dragAccel);
                    if (dragLength > kMaxDragAccel) {
                        dragAccel = mul(dragAccel, kMaxDragAccel / dragLength);
                    }
                    acceleration = add(acceleration, dragAccel);
                }

                const Vec3 next =
                    add(add(particle.pos, relativeVelocity), mul(acceleration, stepSquared));
                particle.prev = particle.pos;
                particle.pos = next;
            }
        }
    }

    void satisfyConstraints() {
        // Structural links keep the grid from tearing, shears keep it from
        // collapsing sideways, and the looser diagonals stop the accordion look
        // a purely structural grid gets when it folds.
        for (int row = 0; row < mRows; ++row) {
            for (int column = 0; column < mColumns; ++column) {
                if (column + 1 < mColumns) {
                    relax(indexOf(column, row), indexOf(column + 1, row), mRestX, 1.0f);
                }
                if (row + 1 < mRows) {
                    relax(indexOf(column, row), indexOf(column, row + 1), mRestY, 1.0f);
                }
                if (column + 1 < mColumns && row + 1 < mRows) {
                    relax(indexOf(column, row), indexOf(column + 1, row + 1), mRestDiagonal, 0.6f);
                    relax(indexOf(column + 1, row), indexOf(column, row + 1), mRestDiagonal, 0.6f);
                }
            }
        }
    }

    // Moves both endpoints half of the error each, except when one of them is
    // pinned: then the free endpoint takes the whole correction, which is what
    // keeps the cape attached to the shoulders instead of dragging them.
    void relax(std::size_t a, std::size_t b, float restLength, float stiffness) {
        Particle& first = mParticles[a];
        Particle& second = mParticles[b];
        const bool pinnedA = isPinned(static_cast<int>(a / static_cast<std::size_t>(mColumns)));
        const bool pinnedB = isPinned(static_cast<int>(b / static_cast<std::size_t>(mColumns)));
        if (pinnedA && pinnedB) return;

        const Vec3 delta = sub(second.pos, first.pos);
        const float distance = length(delta);
        // Coincident particles have no direction to correct along.
        if (distance < 1.0e-6f) return;

        const float correction = (distance - restLength) / distance * stiffness;
        const Vec3 offset = mul(delta, correction);

        if (pinnedA) {
            // A is pinned, so B takes the whole correction: moving the pinned
            // end is what would drag the cape off the shoulders.
            second.pos = sub(second.pos, offset);
        } else if (pinnedB) {
            first.pos = add(first.pos, offset);
        } else {
            first.pos = add(first.pos, mul(offset, 0.5f));
            second.pos = sub(second.pos, mul(offset, 0.5f));
        }
    }

    // Collisions are defined in world space (the body and the ground belong to
    // the world, not to the cape), so each particle is shifted out, corrected
    // and shifted back.
    void applyCollisions(const ClothFrame& frame) {
        for (int row = 1; row < mRows; ++row) {
            for (int column = 0; column < mColumns; ++column) {
                Particle& particle = mParticles[indexOf(column, row)];
                Vec3 world = add(particle.pos, mCollar);

                if (frame.body.radius > 0.0f && world.y >= frame.body.minY &&
                    world.y <= frame.body.maxY) {
                    const float dx = world.x - frame.body.x;
                    const float dz = world.z - frame.body.z;
                    const float radial = std::sqrt(dx * dx + dz * dz);
                    if (radial < frame.body.radius) {
                        if (radial < 1.0e-4f) {
                            // Exactly on the axis: any direction out is fine.
                            world.x += frame.body.radius;
                        } else {
                            const float push = (frame.body.radius - radial) / radial;
                            world.x += dx * push;
                            world.z += dz * push;
                        }
                    }
                }

                if (world.y < frame.floorY) world.y = frame.floorY;

                particle.pos = sub(world, mCollar);
            }
        }
    }

    int mColumns = 0;
    int mRows = 0;
    float mRestX = 0.0f;
    float mRestY = 0.0f;
    float mRestDiagonal = 0.0f;
    float mAccumulator = 0.0f;
    float mPhase = 0.0f;
    // World position of the collar every particle hangs from.
    Vec3 mCollar{};
    bool mSeeded = false;
    std::vector<Particle> mParticles;
};

} // namespace cape
