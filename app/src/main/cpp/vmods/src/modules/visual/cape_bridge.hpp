#pragma once

// Game-memory half of the Cape Physics module: locate the vertex array Bedrock
// renders the cape from, read it, and hand simulated positions back to it.
//
// Two properties make this the safe way to ship a physics cape:
//
//   1. Nothing is patched. No function is hooked and no byte of executable code
//      is touched; the only thing written is heap memory the game itself
//      allocated for its own cape vertices. A mistake here produces a wrong
//      cape, not a broken process, and the module can be toggled off mid-session
//      and the cape simply returns to Bedrock's own simulation.
//   2. Nothing is trusted. The array is not found by a hardcoded member offset
//      (which would be correct for exactly one build) but by validating a
//      candidate libc++ std::vector against what a cape actually looks like,
//      and it is re-validated on *every* read. A cape that was reallocated
//      between the tick and the write downgrades to "do not write this frame"
//      instead of writing into whatever now owns that memory.
//
// Read helpers use memcpy rather than typed casts through the found pointers:
// the offsets inside the Player object are only 8-byte aligned and the compiler
// is allowed to assume aliasing rules hold.

#include "cape_cloth.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace capebridge {

// A cape vertex array that passed validation this frame.
struct Layout {
    std::uintptr_t base = 0;         // first element of the array
    std::size_t vectorOffset = 0;    // where in the owning object the header sits
    std::uint32_t count = 0;         // vertices
    std::uint32_t strideBytes = 0;   // bytes per vertex
    std::int32_t previousOffset = -1; // byte offset of the Verlet "previous" slot, or -1

    bool valid() const { return base != 0 && count != 0 && strideBytes != 0; }

    // True when the game keeps a previous-position slot next to the position.
    // Writing it is what lets the game interpolate our motion smoothly instead
    // of snapping the cape once per tick.
    bool hasPrevious() const { return previousOffset > 0; }

    std::size_t bytes() const { return static_cast<std::size_t>(count) * strideBytes; }
};

// Everything the scan scored, best first. A cape array can be a {position,
// previous} pair array or a position-only array, and from one frame of floats
// those two are not separable with certainty: the grid step and the per-tick
// motion of a cape are the same order of magnitude. So the scan does not hide
// the ambiguity -- it reports every candidate it considered, and the module
// prints them, which is what makes "set the stride override to 12" a five-second
// experiment on a device instead of a guess from a disassembly.
struct Candidate {
    std::size_t vectorOffset = 0;
    std::uint32_t count = 0;
    std::uint32_t strideBytes = 0;
    int score = 0;
};

// Tunables for the search. Kept in one place because they are the knobs a
// tester turns when a new game build moves something around.
struct SearchLimits {
    // How far into the owning object to look. Player::mName sits at 2824 in the
    // vendored offsets, so 0x1000 comfortably covers the whole class plus the
    // tail of the sub-objects that follow it.
    std::size_t scanSize = 0x1000;
    std::uint32_t minVertices = 8;
    std::uint32_t maxVertices = 2048;
    int maxPinnedColumns = 16;

    // A cape is at most a couple of blocks wide and long, and hangs down. Any
    // vector whose vertices are further from the actor than this is not a cape.
    float maxDistanceFromActor = 5.0f;
    float minVerticalExtent = 0.10f;
    float maxVerticalExtent = 3.6f;
    float maxHorizontalExtent = 4.0f;

    // 0 = try every stride in kStrides. Otherwise use exactly this stride,
    // which is the capeStride override the module exposes.
    std::uint32_t strideFilter = 0;

    // A {position, previous} pair has to actually look like one: the game's
    // own integration moves a vertex by well under a block per tick, so a
    // "previous" slot that is far from the position means the stride guess is
    // wrong and this is a different array.
    float maxPreviousDelta = 1.5f;
};

// Stride candidates, in preference order. 24 (position + previous) is what a
// Verlet cape needs, so it is tried first and wins ties; 32 covers a build that
// also keeps an interpolated copy in the same array; 12 is the position-only
// layout, where the game's own buffer does the interpolation for us.
inline constexpr std::uint32_t kStrides[] = {24, 32, 12};

// Any pointer the game might hand us: nonzero, inside the 48-bit canonical
// range Android's kernel maps for user space, and not a small integer that
// wandered in from a size field.
inline bool pointerInUserSpace(std::uintptr_t value) {
    return value >= 0x1000 && (value >> 48) == 0;
}

// Data pointers additionally have to be allocator-aligned. Note this applies
// to begin only: end and capacity are one-past-the-end, so for a float array
// they are 4-byte aligned at best, and demanding 16 would reject every cape
// whose vertex count is odd.
inline bool pointerPlausible(std::uintptr_t value) {
    return pointerInUserSpace(value) && (value & 0xF) == 0;
}

// mincore() based page check. Without this, validating a candidate array means
// dereferencing an attacker-controlled-looking pointer, and a single bad page
// turns the module into a SIGSEGV. Note this can only prove "mapped", never
// "is a float array", which is why the float validation below is not optional.
inline bool readable(const void* address, std::size_t bytes) {
    if (!address || bytes == 0) return false;
    const long pageSizeValue = sysconf(_SC_PAGESIZE);
    if (pageSizeValue <= 0) return false;
    const auto pageSize = static_cast<std::uintptr_t>(pageSizeValue);
    const auto start = reinterpret_cast<std::uintptr_t>(address);
    const auto pageStart = start & ~(pageSize - 1);
    const auto pageEnd = (start + bytes + pageSize - 1) & ~(pageSize - 1);
    const auto pageCount = static_cast<std::size_t>((pageEnd - pageStart) / pageSize);
    if (pageCount == 0 || pageCount > 4096) return false;

    // Stack allocation would be unbounded for huge ranges, so cap the work: a
    // cape vertex array never spans more than a handful of pages.
    if (pageCount > 64) return false;
    std::uint8_t resident[64];
    if (mincore(reinterpret_cast<void*>(pageStart), pageCount * pageSize, resident) != 0) return false;
    for (std::size_t i = 0; i < pageCount; ++i) {
        if ((resident[i] & 1) == 0) return false;
    }
    return true;
}

// How much of [address, address + bytes) is resident, rounded down to a page.
//
// mincore() reports the whole range as unreadable as soon as one page in it is
// unmapped, so asking for "0x1000 bytes past the player object" when the object
// happens to end near the tail of its allocation would turn into "refuse the
// entire scan". Walking page by page turns that into "scan what is there".
inline std::size_t readablePrefix(const void* address, std::size_t bytes) {
    if (!address || bytes == 0) return 0;
    const long pageSizeValue = sysconf(_SC_PAGESIZE);
    if (pageSizeValue <= 0) return 0;
    const auto pageSize = static_cast<std::size_t>(pageSizeValue);
    const auto start = reinterpret_cast<std::uintptr_t>(address);
    const auto firstPage = start / pageSize;
    const auto lastPage = (start + bytes - 1) / pageSize;

    std::size_t residentBytes = 0;
    std::uint8_t vector[1];
    for (auto page = firstPage; page <= lastPage; ++page) {
        const auto pageAddress = reinterpret_cast<void*>(page * pageSize);
        if (mincore(pageAddress, pageSize, vector) != 0 || (vector[0] & 1) == 0) break;
        const std::size_t pageEnd = (page + 1) * pageSize - start;
        residentBytes = std::min(pageEnd, bytes);
    }
    return residentBytes;
}

// Reads count vertices out of `layout` into `out`, validating every float.
// Returns false without touching `out` if any single value is unusable, which
// the caller treats as "the array moved, re-probe".
inline bool readVertices(const Layout& layout, capephysics::Vec3 actorPosition, const SearchLimits& limits,
                        std::vector<capephysics::Vec3>& out) {
    if (!layout.valid()) return false;
    if (!readable(reinterpret_cast<const void*>(layout.base), layout.bytes())) return false;

    out.assign(layout.count, capephysics::Vec3{});
    float minY = 1e30f;
    float maxY = -1e30f;
    float minX = 1e30f;
    float maxX = -1e30f;
    float minZ = 1e30f;
    float maxZ = -1e30f;
    bool worldLike = false;

    for (std::uint32_t i = 0; i < layout.count; ++i) {
        float values[3]{};
        std::memcpy(values, reinterpret_cast<const std::uint8_t*>(layout.base) +
                                 static_cast<std::size_t>(i) * layout.strideBytes,
                    sizeof(values));
        const capephysics::Vec3 position{values[0], values[1], values[2]};
        if (!capephysics::Vec3::finite(position)) return false;

        // Either the array is world space (near the actor) or model space (near
        // its own origin). Both are usable; which one it is, is the
        // SpaceTracker's job to decide later.
        const bool nearActor = (position - actorPosition).lengthSquared() < limits.maxDistanceFromActor * limits.maxDistanceFromActor;
        const bool nearOrigin = position.lengthSquared() < limits.maxDistanceFromActor * limits.maxDistanceFromActor;
        if (!nearActor && !nearOrigin) return false;
        if (nearActor) worldLike = true;

        out[i] = position;
        minY = std::min(minY, position.y);
        maxY = std::max(maxY, position.y);
        minX = std::min(minX, position.x);
        maxX = std::max(maxX, position.x);
        minZ = std::min(minZ, position.z);
        maxZ = std::max(maxZ, position.z);
    }

    const float vertical = maxY - minY;
    const float horizontal = std::sqrt((maxX - minX) * (maxX - minX) + (maxZ - minZ) * (maxZ - minZ));
    if (!(vertical >= limits.minVerticalExtent && vertical <= limits.maxVerticalExtent)) return false;
    if (!(horizontal >= 0.01f && horizontal <= limits.maxHorizontalExtent)) return false;
    (void)worldLike;
    return true;
}

// Picks the vertex stride that explains the vector's byte size, and validates
// the run of floats. Returns the score of the match (0 = not a cape array);
// higher is better, which lets the search prefer a real grid over an unrelated
// vector that happens to hold a few small finite floats.
inline int scoreStride(std::uintptr_t base, std::size_t byteSize, std::uint32_t strideBytes,
                       const SearchLimits& limits, capephysics::Vec3 actorPosition) {
    if (strideBytes == 0 || byteSize % strideBytes != 0) return 0;
    if (limits.strideFilter != 0 && strideBytes != limits.strideFilter) return 0;
    const std::size_t count = byteSize / strideBytes;
    if (count < limits.minVertices || count > limits.maxVertices) return 0;
    if (!readable(reinterpret_cast<const void*>(base), byteSize)) return 0;

    std::vector<capephysics::Vec3> positions;
    positions.resize(count);
    float minY = 1e30f;
    float maxY = -1e30f;
    float minX = 1e30f;
    float maxX = -1e30f;
    float minZ = 1e30f;
    float maxZ = -1e30f;
    for (std::size_t i = 0; i < count; ++i) {
        float values[3]{};
        std::memcpy(values, reinterpret_cast<const std::uint8_t*>(base) + i * strideBytes, sizeof(values));
        const capephysics::Vec3 position{values[0], values[1], values[2]};
        if (!capephysics::Vec3::finite(position)) return 0;
        if ((position - actorPosition).lengthSquared() > limits.maxDistanceFromActor * limits.maxDistanceFromActor &&
            position.lengthSquared() > limits.maxDistanceFromActor * limits.maxDistanceFromActor) {
            return 0;
        }
        if (strideBytes >= 24) {
            float previousValues[3]{};
            std::memcpy(previousValues,
                        reinterpret_cast<const std::uint8_t*>(base) + i * strideBytes + 12, sizeof(previousValues));
            const capephysics::Vec3 previous{previousValues[0], previousValues[1], previousValues[2]};
            if (!capephysics::Vec3::finite(previous)) return 0;
            if ((previous - position).length() > limits.maxPreviousDelta) return 0;
        }
        positions[i] = position;
        minY = std::min(minY, position.y);
        maxY = std::max(maxY, position.y);
        minX = std::min(minX, position.x);
        maxX = std::max(maxX, position.x);
        minZ = std::min(minZ, position.z);
        maxZ = std::max(maxZ, position.z);
    }

    const float vertical = maxY - minY;
    const float horizontal = std::sqrt((maxX - minX) * (maxX - minX) + (maxZ - minZ) * (maxZ - minZ));
    if (!(vertical >= limits.minVerticalExtent && vertical <= limits.maxVerticalExtent)) return 0;
    if (!(horizontal >= 0.01f && horizontal <= limits.maxHorizontalExtent)) return 0;

    const int pinned = capephysics::detectPinnedRow(positions.data(), count, limits.maxPinnedColumns);
    if (pinned < 0) return 0;

    // A cape mesh is a grid; a vector that only looks like one because the
    // player stands next to a block of small floats will rarely divide.
    int score = 10 + static_cast<int>(std::min<std::size_t>(count, 64));
    if (count % static_cast<std::size_t>(pinned) == 0 && count / static_cast<std::size_t>(pinned) >= 2) {
        float spacing = 0.0f;
        const capephysics::Topology topology =
            capephysics::inferTopology(positions.data(), count, pinned, spacing);
        if (topology != capephysics::Topology::Cloud) score += 100;
        else score += 20;
    }
    return score;
}

// Scans `objectSize` bytes of an object for the cape vertex array. `found` is
// only written when a candidate beats `minScore`, which lets a caller keep a
// previously good match unless something clearly better shows up.
inline bool search(std::uintptr_t objectBase, std::size_t objectSize, capephysics::Vec3 actorPosition,
                   const SearchLimits& limits, Layout& found, int& bestScoreOut, std::size_t& probesOut,
                   std::vector<Candidate>* candidatesOut = nullptr) {
    probesOut = 0;
    if (!objectBase) return false;
    if (objectSize < 3 * sizeof(std::uintptr_t)) return false;
    objectSize = readablePrefix(reinterpret_cast<const void*>(objectBase), objectSize);
    if (objectSize < 3 * sizeof(std::uintptr_t)) return false;

    for (std::size_t offset = 0x40; offset + 3 * sizeof(std::uintptr_t) <= objectSize; offset += 8) {
        std::uintptr_t header[3]{};
        std::memcpy(header, reinterpret_cast<const std::uint8_t*>(objectBase) + offset, sizeof(header));
        const std::uintptr_t begin = header[0];
        const std::uintptr_t finish = header[1];
        const std::uintptr_t capacity = header[2];
        if (!pointerPlausible(begin) || !pointerInUserSpace(finish)) continue;
        if (finish < begin) continue;
        if (capacity != 0 && !pointerInUserSpace(capacity)) continue;
        if (capacity != 0 && (capacity < finish || capacity - begin > limits.maxVertices * 64)) continue;
        ++probesOut;

        const std::size_t byteSize = finish - begin;
        if (byteSize < limits.minVertices * 12 || byteSize > limits.maxVertices * 64) continue;

        for (const std::uint32_t stride : kStrides) {
            const int score = scoreStride(begin, byteSize, stride, limits, actorPosition);
            if (score <= 0) continue;
            if (candidatesOut && candidatesOut->size() < 16) {
                candidatesOut->push_back(Candidate{offset, static_cast<std::uint32_t>(byteSize / stride), stride, score});
            }
            // Preference order, not best score: a smaller stride always scores
            // higher because it sees more vertices, which would make it win
            // every head-to-head even when it is the wrong reading.
            if (score <= bestScoreOut) break;
            Layout candidate{};
            candidate.base = begin;
            candidate.vectorOffset = offset;
            candidate.count = static_cast<std::uint32_t>(byteSize / stride);
            candidate.strideBytes = stride;
            candidate.previousOffset = stride >= 24 ? 12 : -1;
            found = candidate;
            bestScoreOut = score;
            break;
        }
    }
    return found.valid();
}

// Same validation as search(), for a single caller-supplied offset: the offset
// the debug overlay printed on a previous run, pinned in the config to skip the
// scan. The candidate is still fully validated, because "a tester wrote down an
// offset" is a claim about a build, not a guarantee about this one.
inline bool searchAt(std::uintptr_t objectBase, std::size_t offset, capephysics::Vec3 actorPosition,
                     const SearchLimits& limits, Layout& found) {
    if (!objectBase || offset < sizeof(std::uintptr_t[3])) return false;
    if (readablePrefix(reinterpret_cast<const void*>(objectBase), offset + 3 * sizeof(std::uintptr_t)) <
        offset + 3 * sizeof(std::uintptr_t)) {
        return false;
    }

    std::uintptr_t header[3]{};
    std::memcpy(header, reinterpret_cast<const std::uint8_t*>(objectBase) + offset, sizeof(header));
    if (!pointerPlausible(header[0]) || !pointerInUserSpace(header[1])) return false;
    if (header[1] < header[0]) return false;
    const std::size_t byteSize = header[1] - header[0];
    if (byteSize < limits.minVertices * 12 || byteSize > limits.maxVertices * 64) return false;

    for (const std::uint32_t stride : kStrides) {
        if (scoreStride(header[0], byteSize, stride, limits, actorPosition) <= 0) continue;
        found = Layout{};
        found.base = header[0];
        found.vectorOffset = offset;
        found.count = static_cast<std::uint32_t>(byteSize / stride);
        found.strideBytes = stride;
        found.previousOffset = stride >= 24 ? 12 : -1;
        return true;
    }
    return false;
}

// Writes the simulated positions back. Pinned vertices are skipped (the game
// owns the shoulder line) and so is any vertex whose result is not finite or
// whose target moved, which is what "the hook degrades to a no-op" means in
// practice. Returns the number of vertices actually written.
inline int writeVertices(const Layout& layout, const std::vector<capephysics::Cloth::Particle>& particles,
                        const std::vector<char>& pinned, bool writePrevious,
                        const std::vector<capephysics::Vec3>& reference, float maxDeviation) {
    if (!layout.valid() || layout.count != particles.size()) return 0;
    if (!readable(reinterpret_cast<const void*>(layout.base), layout.bytes())) return 0;

    int written = 0;
    for (std::uint32_t i = 0; i < layout.count; ++i) {
        if (i < pinned.size() && pinned[i]) continue;
        const capephysics::Vec3& position = particles[i].position;
        if (!capephysics::Vec3::finite(position)) continue;
        if (i < reference.size()) {
            const capephysics::Vec3 offset = position - reference[i];
            const float distance = offset.length();
            if (maxDeviation > 0.0f && distance > maxDeviation) continue;
        }

        auto* slot = reinterpret_cast<std::uint8_t*>(layout.base) + static_cast<std::size_t>(i) * layout.strideBytes;
        const float values[3] = {position.x, position.y, position.z};
        std::memcpy(slot, values, sizeof(values));
        if (writePrevious && layout.hasPrevious()) {
            const capephysics::Vec3& previous = particles[i].previous;
            if (capephysics::Vec3::finite(previous)) {
                const float previousValues[3] = {previous.x, previous.y, previous.z};
                std::memcpy(slot + layout.previousOffset, previousValues, sizeof(previousValues));
            }
        }
        ++written;
    }
    return written;
}

} // namespace capebridge
