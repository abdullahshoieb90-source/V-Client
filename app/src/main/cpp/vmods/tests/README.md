# AutoArmor screen safety regression

The screen policy test runs on a host without the Android SDK. From the repository root:

```sh
mkdir -p build/tests
g++ -std=c++20 -Wall -Wextra -Werror -pedantic \
  app/src/main/cpp/vmods/tests/autoarmor_screen_test.cpp \
  -o build/tests/autoarmor_screen_test
build/tests/autoarmor_screen_test
```

Compile-time assertions cover supported inventory classes, storage/unknown/unreadable
classes, misleading class-name substrings, and the container-slot veto. This tests
the policy, not the game's RTTI or screen bindings.

## In-game checks (Android device required)

With AutoArmor enabled and armor in the inventory/hotbar:

1. Open an empty chest, then a populated chest. Wait several delays. No armor
   should move into the chest or be removed from the player's armor slots.
2. Tap the player inventory, hotbar, and chest slots while the chest is open.
   Wait again: taps must not enable AutoArmor on that screen.
3. Repeat with a double chest, shulker box, and furnace. Repeat the chest case
   with ChestStealer enabled; AutoArmor must not send acquired armor back.
4. Close storage and open the player's own inventory. Armor should equip as
   before; a stronger piece should replace a weaker worn piece when swapping
   is enabled. Verify Keep Elytra and Swap Worn Armor still apply.
5. Switch rapidly from inventory to chest during the move delay and between
   the unequip/equip steps of a swap. No subsequent move may go into storage.
6. Enable Debug Log: an unknown/unreadable controller must report that the
   screen is not recognized and perform no moves, even after a player-side tap.
