# Host tests for the built-in modules

These run on a workstation with a plain C++20 compiler - no Android toolchain,
no device. The module under test is compiled **unmodified** (the same
translation unit the Gradle build compiles) and linked against a small fake
game, so what is exercised is the module's own logic and the exact calls it
makes into the game.

## AutoArmor

```sh
sh app/src/main/cpp/vmods/tests/run.sh
```

`autoarmor_host_test.cpp` provides the fake game:

* a player container (36 stacks, `ItemStackSize` apart, plus the four armor
  slots) with the layout the SDK reads - the shared item counter at `0x8`, the
  item behind it, the count at `0x22`;
* container screens with the collections a screen binds (`armor_items`,
  `inventory_items`, `hotbar_items`, and `container_items` for a chest);
* fake versions of `_getItemStack`, `_handleAutoPlace` and `_handleDropItem`,
  handed to the module through `bedrocktools::memory::resolve`, exactly where
  the real ones come from.

The fake game records as **fatal** the calls that take the real game down, so a
regression shows up as a failed check instead of a crash on a device:

* `_handleAutoPlace` on `hotbar_items` - the screen does not register the
  hotbar's collection in the auto-place order map the quick-move resolves its
  collection through;
* `_handleDropItem` while a screen other than the one the drop callback was
  built for is open;
* any move on a storage screen, where the same quick-move means "put it into
  the container" and the armor goes into the chest.

The scenarios:

| Scenario | What it proves |
| --- | --- |
| hotbar piece | The best piece sits in the hotbar: nothing is called on `hotbar_items`, the better piece in the grid is worn instead, and the HUD tells the player to move the hotbar piece. |
| grid piece | The plain swap still works: the worn piece comes off, the better one goes on, one move per step. |
| chest screen | A tap on the player's side of a chest screen does not turn that screen into one the module moves things on. |

`run.sh` expects `nlohmann/json.hpp` (which the real build gets from the
preloader's FetchContent step). It looks under `$TMPDIR/vmods-host-deps` by
default; point `JSON_INCLUDE` at a directory holding `nlohmann/json.hpp` to use
another copy:

```sh
JSON_INCLUDE=/path/to/deps sh app/src/main/cpp/vmods/tests/run.sh
```

What this cannot check: the real signature table and the real game. Whether a
call the module makes is safe on a given `libminecraftpe.so` build is still a
device question - these tests only pin down which calls the module makes.
