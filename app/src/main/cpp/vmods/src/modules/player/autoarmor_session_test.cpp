// Standalone test for the AutoArmor session policy. Host-only, not part of
// the Android build (vmods CMake lists its sources explicitly):
//
//   g++ -std=c++20 -Wall -Wextra -I . autoarmor_session_test.cpp -o /tmp/autoarmor_session_test && /tmp/autoarmor_session_test
//
// Run from the directory holding autoarmor_session.hpp.

#include "autoarmor_session.hpp"

#include <cstdint>
#include <cstdio>

namespace {

using bedrocktools::autoarmor::SessionPolicy;
using OpenAction = SessionPolicy::OpenAction;

int failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("ok   %s\n", name);
    } else {
        std::printf("FAIL %s\n", name);
        ++failures;
    }
}

constexpr std::int64_t T0 = 100000;

// 1. Clean inventory open: accept, keep working on its duplicate report, end
// on its own close.
void cleanInventorySession() {
    SessionPolicy policy;
    auto opened = policy.onOpened(11, T0);
    check(opened.action == OpenAction::Accept && !opened.sessionReset, "clean open accepted");
    check(policy.active() && policy.activeId() == 11, "session active");
    auto duplicate = policy.onOpened(11, T0 + 5);
    check(duplicate.action == OpenAction::Keep && !duplicate.sessionReset, "same-screen duplicate kept");
    check(policy.active() && policy.activeId() == 11, "session survives duplicate");
    check(!policy.onClosed(12), "other close ignored");
    check(policy.active(), "session survives other close");
    check(!policy.onClosed(0), "null close ignored");
    check(policy.active(), "session survives null close");
    check(policy.onClosed(11), "own close ends session");
    check(!policy.active(), "session inactive after close");
}

// 2. Tapped chest: the matching open is rejected, and so is its duplicate -
// the duplicate must not slip through on the consumed arm.
void tappedChestRejected() {
    SessionPolicy policy;
    check(!policy.onUseItemOn(T0), "tap without session reports no reset");
    auto first = policy.onOpened(21, T0 + 120);
    check(first.action == OpenAction::Reject, "matched chest rejected");
    check(!policy.active(), "no session after match");
    auto duplicate = policy.onOpened(21, T0 + 125);
    check(duplicate.action == OpenAction::Reject, "duplicate report of matched screen rejected");
    // The inventory right after looting still opens: the arm was consumed by
    // the match instead of lingering for the whole window.
    auto inventory = policy.onOpened(22, T0 + 900);
    check(inventory.action == OpenAction::Accept, "inventory after chest accepted");
    check(policy.onClosed(22), "inventory close ends session");
    check(!policy.onClosed(21), "matched close reports nothing once idle");
}

// 3. A duplicate report with a different id inside the tail is rejected too.
void duplicateWithOtherIdRejectedInTail() {
    SessionPolicy policy;
    policy.onUseItemOn(T0);
    check(policy.onOpened(31, T0 + 100).action == OpenAction::Reject, "match rejected");
    check(policy.onOpened(32, T0 + 150).action == OpenAction::Reject, "other id inside tail rejected");
    check(!policy.active(), "no session after tail reject");
}

// 4. A screen that opens after the arm expired looks like the inventory and is
// accepted (residual risk: a very slow container open; the module then aborts
// after failed moves instead of emptying the armor into it).
void expiredArmAccepts() {
    SessionPolicy policy;
    policy.onUseItemOn(T0);
    auto opened = policy.onOpened(41, T0 + SessionPolicy::kMatchWindowMs + 1);
    check(opened.action == OpenAction::Accept, "open past the window accepted");
}

// 5. Reports without a controller never clear a live arm.
void nullOpenPreservesArm() {
    SessionPolicy policy;
    policy.onUseItemOn(T0);
    check(policy.onOpened(0, T0 + 50).action == OpenAction::Keep, "null open kept");
    check(policy.onOpened(51, T0 + 100).action == OpenAction::Reject, "arm still matches after null open");
}

// 6. A tap while a session is active ends it (the screen must be gone, so the
// controller would be stale) and arms the tap.
void tapWhileActiveResets() {
    SessionPolicy policy;
    check(policy.onOpened(61, T0).action == OpenAction::Accept, "inventory accepted");
    check(policy.onUseItemOn(T0 + 500), "tap during session reports reset");
    check(!policy.active(), "session dropped by tap");
    check(policy.onOpened(62, T0 + 600).action == OpenAction::Reject, "tap still arms");
}

// 7. Two failed moves in a row abort and forbid the screen; a passed move
// resets the count.
void consecutiveFailuresAbort() {
    SessionPolicy policy;
    policy.onOpened(71, T0);
    check(!policy.onMoveFailed(T0 + 300), "first failure continues");
    check(policy.active(), "session survives first failure");
    policy.onMovePassed();
    check(!policy.onMoveFailed(T0 + 600), "failure after pass continues");
    check(policy.onMoveFailed(T0 + 900), "second consecutive failure aborts");
    check(!policy.active(), "aborted session inactive");
    check(policy.onOpened(71, T0 + 950).action == OpenAction::Reject, "aborted screen forbidden");
    check(policy.onOpened(71, T0 + SessionPolicy::kForbiddenMs + 1000).action == OpenAction::Accept,
          "forbidden entry expires");
}

// 8. A screen that shows container items after being accepted is forbidden.
void wrongScreenAbortForbids() {
    SessionPolicy policy;
    policy.onOpened(81, T0);
    policy.abortAsWrongScreen(T0 + 100);
    check(!policy.active(), "wrong-screen abort drops session");
    check(policy.onOpened(81, T0 + 200).action == OpenAction::Reject, "wrong screen forbidden");
    check(!policy.onClosed(81), "forbidden close while idle reports no reset");
    check(policy.onOpened(81, T0 + SessionPolicy::kForbiddenMs + 100).action == OpenAction::Accept,
          "forbidden expiry allows reopen");
}

// 9. A different screen replacing the session resets it and is evaluated.
void replacedScreenResets() {
    SessionPolicy policy;
    check(policy.onOpened(91, T0).action == OpenAction::Accept, "first screen accepted");
    auto replaced = policy.onOpened(92, T0 + 100);
    check(replaced.action == OpenAction::Accept && replaced.sessionReset, "replacement resets and accepts");
    check(policy.activeId() == 92, "session follows replacement");
    check(policy.onClosed(92), "replacement close ends session");
}

// 10. The forbidden set evicts the oldest entry when full.
void forbiddenEviction() {
    SessionPolicy policy;
    for (int i = 0; i < SessionPolicy::kMaxForbidden; ++i) {
        policy.onUseItemOn(T0 + i * 10);
        check(policy.onOpened(100 + i, T0 + i * 10 + 5).action == OpenAction::Reject, "match rejected");
    }
    policy.onUseItemOn(T0 + 100);
    check(policy.onOpened(200, T0 + 105).action == OpenAction::Reject, "overflow match rejected");
    // Entry 100 was evicted while the newer ones are still forbidden.
    check(policy.onOpened(201, T0 + 500).action == OpenAction::Accept, "sanity: unknown screen accepted");
    check(policy.onOpened(101, T0 + 600).action == OpenAction::Reject, "newer entry still forbidden");
}

} // namespace

int main() {
    cleanInventorySession();
    tappedChestRejected();
    duplicateWithOtherIdRejectedInTail();
    expiredArmAccepts();
    nullOpenPreservesArm();
    tapWhileActiveResets();
    consecutiveFailuresAbort();
    wrongScreenAbortForbids();
    replacedScreenResets();
    forbiddenEviction();
    if (failures == 0) {
        std::printf("all session policy tests passed\n");
        return 0;
    }
    std::printf("%d test(s) failed\n", failures);
    return 1;
}
