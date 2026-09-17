#pragma once

// Session policy for the AutoArmor module: decides which container screens
// the module may quick-move armor on.
//
// The game's quick-move ("auto place") routes by screen: on the player's own
// inventory screen it equips armor, on any other container screen it moves the
// stack into that container. AutoArmor must therefore only ever act on the
// own-inventory screen, and every screen that arrives through ScreenStateEvent
// has to prove it is one:
//
//   * A screen that opens shortly after the player used a block (tapped or
//     placed: chest, crafting table, furnace, ...) belongs to that block and
//     is rejected. The arm is consumed by the match instead of expiring, so a
//     quickly re-opened inventory right after looting a chest still works, and
//     a short tail past the match keeps a double-reported open from slipping
//     through on the consumed arm.
//   * A matched screen is remembered as forbidden until it closes, so even a
//     repeatedly reported open can never be accepted later.
//   * A closed screen can never end a session it does not own, and reports
//     without a controller are ignored entirely instead of clearing the arm.
//
// Two failure modes remain and are handled by the module on top of this
// policy: a screen whose items only bind after it opened (rejected once the
// container grid shows anything), and a screen the arm never matched - a very
// slow server round trip, or a container the server opened on its own. There
// the module aborts the session after consecutive moves fail to equip, which
// caps the damage instead of emptying the armor into the container.
//
// Pure logic over millisecond timestamps and opaque controller ids, so the
// safety-critical decisions can be unit-tested on the host without the game
// (see autoarmor_session_test.cpp). The module feeds it game events and drops
// its session data whenever the policy drops the session.

#include <array>
#include <cstdint>

namespace bedrocktools::autoarmor {

class SessionPolicy {
public:
    // A block tap may open its screen up to this long afterwards (one server
    // round trip). A longer window would also catch laggier opens, but every
    // block placed re-arms, so it would just as well reject an inventory
    // opened right after building.
    static constexpr std::int64_t kMatchWindowMs = 1000;
    // After a tap matched a screen, further opens are still rejected for a
    // moment: one screen can report "opened" twice, and the second report
    // must not be accepted on the consumed arm.
    static constexpr std::int64_t kTailMs = 200;
    // A screen matched to a block tap stays known-bad this long. The entry is
    // only consulted when a screen opens, so the lifetime just has to cover
    // late duplicate reports; a screen that is already open never re-opens.
    static constexpr std::int64_t kForbiddenMs = 10000;
    static constexpr int kMaxForbidden = 4;
    // Moves that did not equip their piece, in a row, before the session is
    // treated as a wrong screen and aborted. A single failure can be lag (the
    // swap is judged before the server round trip comes back) or the player
    // interfering mid-session; two in a row mean the moves go elsewhere.
    static constexpr int kMaxConsecutiveFailures = 2;

    enum class OpenAction {
        Accept,
        Reject,
        // Nothing changed: a spurious report, or a duplicate report for the
        // screen the session is already working on.
        Keep,
    };

    struct OpenResult {
        OpenAction action = OpenAction::Reject;
        // The policy dropped a session (a different screen replaced the
        // previous one); the caller must drop its session data too.
        bool sessionReset = false;
    };

    bool active() const { return m_active; }
    std::uint64_t activeId() const { return m_activeId; }

    // A block was used. True when a session was active: a tap means no modal
    // screen can still be open, so a live session lost its screen without a
    // close report and the caller must drop its data (its controller would be
    // stale). The tap arms regardless.
    bool onUseItemOn(std::int64_t nowMs) {
        const bool wasActive = m_active;
        m_active = false;
        m_activeId = 0;
        m_consecutiveFailures = 0;
        m_armed = true;
        m_armedAt = nowMs;
        return wasActive;
    }

    OpenResult onOpened(std::uint64_t id, std::int64_t nowMs) {
        pruneForbidden(nowMs);
        OpenResult result;
        // A report without a controller is spurious. It must not clear a live
        // arm: the real open it precedes still has to match the tap.
        if (id == 0) {
            result.action = OpenAction::Keep;
            return result;
        }
        if (m_active) {
            // The same screen reporting twice keeps its session and its data.
            if (id == m_activeId) {
                result.action = OpenAction::Keep;
                return result;
            }
            // A different screen replaced the previous one; that session is
            // over and the newcomer is evaluated on its own below.
            m_active = false;
            m_activeId = 0;
            m_consecutiveFailures = 0;
            result.sessionReset = true;
        }
        if (isForbidden(id)) {
            result.action = OpenAction::Reject;
            return result;
        }
        if (m_armed && nowMs - m_armedAt <= kMatchWindowMs) {
            // The tap's screen: remember it as bad, consume the arm and keep
            // a short tail for its duplicate report.
            m_armed = false;
            m_tailUntil = nowMs + kTailMs;
            forbid(id, nowMs);
            result.action = OpenAction::Reject;
            return result;
        }
        if (nowMs <= m_tailUntil) {
            result.action = OpenAction::Reject;
            return result;
        }
        m_armed = false;
        m_active = true;
        m_activeId = id;
        m_consecutiveFailures = 0;
        result.action = OpenAction::Accept;
        return result;
    }

    // True when the caller must drop its session data. Only the session's own
    // close ends it; anything else (including a report without a controller,
    // which a real close never carries) is ignored.
    bool onClosed(std::uint64_t id) {
        unforbid(id);
        if (!m_active || id == 0 || id != m_activeId) return false;
        m_active = false;
        m_activeId = 0;
        m_consecutiveFailures = 0;
        return true;
    }

    void onMovePassed() { m_consecutiveFailures = 0; }

    // A requested move did not equip its piece. True when the session must be
    // aborted: the screen is not the own inventory, so it is forbidden and
    // dropped instead of moving more armor into it.
    bool onMoveFailed(std::int64_t nowMs) {
        if (++m_consecutiveFailures < kMaxConsecutiveFailures) return false;
        abortAsWrongScreen(nowMs);
        return true;
    }

    // The accepted screen turned out to show an external container after all:
    // forbid and drop it.
    void abortAsWrongScreen(std::int64_t nowMs) {
        if (m_activeId != 0) forbid(m_activeId, nowMs);
        m_active = false;
        m_activeId = 0;
        m_consecutiveFailures = 0;
    }

    void resetSession() {
        m_active = false;
        m_activeId = 0;
        m_armed = false;
        m_armedAt = 0;
        m_tailUntil = 0;
        m_consecutiveFailures = 0;
    }

private:
    struct ForbiddenEntry {
        std::uint64_t id = 0;
        std::int64_t expires = 0;
    };

    void pruneForbidden(std::int64_t nowMs) {
        for (auto& entry : m_forbidden) {
            if (entry.id != 0 && entry.expires <= nowMs) entry = ForbiddenEntry{};
        }
    }

    bool isForbidden(std::uint64_t id) const {
        if (id == 0) return false;
        for (const auto& entry : m_forbidden) {
            if (entry.id == id) return true;
        }
        return false;
    }

    void forbid(std::uint64_t id, std::int64_t nowMs) {
        if (id == 0) return;
        pruneForbidden(nowMs);
        for (auto& entry : m_forbidden) {
            if (entry.id == id) {
                entry.expires = nowMs + kForbiddenMs;
                return;
            }
        }
        ForbiddenEntry* slot = &m_forbidden[0];
        for (auto& entry : m_forbidden) {
            if (entry.id == 0) {
                slot = &entry;
                break;
            }
            if (entry.expires < slot->expires) slot = &entry;
        }
        slot->id = id;
        slot->expires = nowMs + kForbiddenMs;
    }

    void unforbid(std::uint64_t id) {
        if (id == 0) return;
        for (auto& entry : m_forbidden) {
            if (entry.id == id) entry = ForbiddenEntry{};
        }
    }

    bool m_active = false;
    std::uint64_t m_activeId = 0;
    bool m_armed = false;
    std::int64_t m_armedAt = 0;
    std::int64_t m_tailUntil = 0;
    int m_consecutiveFailures = 0;
    std::array<ForbiddenEntry, kMaxForbidden> m_forbidden{};
};

} // namespace bedrocktools::autoarmor
