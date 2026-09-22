#pragma once

#include <cstdint>
#include <string>

namespace bedrocktools::core::gamehooks {

bool install();
void uninstall();
void* clientInstance();

// The game's own container slot selection - what a tap on a screen slot runs -
// in the unhooked form. A module that synthesizes slot selections (a drag:
// pick one slot up, drop it into another) calls this instead of the hooked
// function, so its taps do not reach the event bus as player taps.
bool containerSlotSelectedAvailable();
std::uint32_t invokeContainerSlotSelected(void* controller, const std::string& collection, int index);

// The hooked slot-selection handler's own address: the point of the game code
// where its detour is installed, which is also the value a container
// controller's vtable holds for the virtual. nullptr when the signature is
// not resolved.
void* containerSlotSelectedAddress();

// Whether `address` is inside the game's own library (used to sanity-check a
// vtable pointer before it is walked).
bool insideGameLibrary(const void* address);

// Looks `target` - the hooked slot-selection handler - up in the controller's
// vtable and hands over the virtual functions immediately before and after
// it. The container screen's slot handlers sit next to each other in the
// vtable; on current builds one of the neighbours is the touch-down "press"
// handler that a move pairs with the select handler, and it has no signature
// of its own, so it can only be found this way. Returns false when the
// controller is not one of this build's container screen controllers - or the
// handler is not one of its virtuals - in which case the caller falls back to
// select-only behaviour.
bool containerSlotHandlerNeighbours(void* controller, const void* target, void** before, void** after);

}
