# CraftControl (ASE)

Per-map item rules for ARK: Survival Evolved: items that can't be crafted, and items that can't be used,
equipped or placed while players keep them. See the [repository README](../README.md) for the overview.

## How it works

- `config.json` has a `Global` section and one section per map. The rules in force are `Global` plus the
  section of the map the server runs. Map names match without regard to case, and a section written for
  ASA as `TheIsland_WP` also matches the ASE map `TheIsland`, so one config can serve both games.
- **Crafting:** `AShooterPlayerController::ServerCraftItem` (every craft a player asks for, in any inventory,
  station or creature) and `UPrimalInventoryComponent::AddToCraftQueue` (the craft queue, which also covers
  crafts no player started) are hooked. Both are needed: some stations craft without using the queue. A class in `Block` or `BlockCraft` is not
  queued and the player gets the `Craft` message. Repairs are never touched.
- **Using:** `AShooterPlayerController::ServerRequestInventoryUseItem` (inventory and hotbar use, which also
  equips weapons and tools), `...UseItemWithItem` and `...UseItemWithActor` are hooked. An item in `Block` is
  not used. Engrams and blueprints are left alone.
- **Equipping:** `UPrimalItem::AllowEquipItem` is hooked and says no for an item in `Block`, whatever it is
  being equipped into (armor on a player, a saddle on a creature).
- **Placing:** `APrimalStructure::IsAllowedToBuild` is hooked. A placement the game allows is refused when the
  structure's class is in `BlockPlace`, when the item the player is placing from is in `Block` (taken from
  `ServerRequestPlaceStructure`, the placement request), or when the item the structure consumes (`ConsumesPrimalItem`) is in
  `Block`. Every structure an item can place (size variants, tier pieces, light kits) names that item, so
  listing the item covers all of them. A structure with no consumed item falls back to the item in the
  player's inventory that builds it. Structures already in the world are not touched; clear them with
  `DestroyAll`.
- **Station recipes:** many stations carry their recipes themselves as engram items in their own inventory
  (the Fabricator, Industrial Forge, Chemistry Bench, cooking pots). When a station sets them up
  (`InitDefaultInventory`) and when a player opens a station (`ServerViewRemoteInventory`), recipes the map
  can't craft (`Block` and `BlockCraft`) are taken out (`General.RemoveStationRecipes`), and `AddEngrams`
  recipes for that station are put in, so the list matches the map's rules. Only structure inventories are changed: a player's learned engrams and creature inventories are
  never touched. A removed recipe may only come back after a restart or in a newly built station.
- **Already equipped** (`General.UnequipBlocked`): once a second, items in `Block` are taken out of online
  players' equipment slots and hands and go back into the inventory.
- **Child classes** (`General.IncludeChildClasses`): a listed class also covers every class made from it.
  Mods that build their items and structures as children of the vanilla ones (Cyber Structures, for
  example) follow the vanilla entry: `Forge_C` in `BlockPlace` also stops a mod forge whose parent is
  `Forge_C`. List a mod's own class to block only that one, or set the option to false for exact names only.
- Decisions are cached per class, so after the first time a class is seen a hook costs one hash lookup.
- Messages are limited to one per player per `MessageCooldownSeconds`.

## What the first test has to show

Run these on the test server with a few items in `Maps.<that map>.Block` and one in `BlockCraft`:

1. The log shows `Map <name>: Global + Maps.<name> (N rule(s) in force)` a second after the map is up.
2. Crafting a `Block` or `BlockCraft` item from the player inventory, a smithy/fabricator and a creature
   inventory is refused with the message, and nothing is queued. Repairs still work.
3. Eating/drinking a blocked consumable, using a blocked tool or weapon from the inventory and from the
   hotbar, and dragging a blocked item onto another item or a creature are refused.
4. Equipping blocked armor and a blocked saddle is refused, and the item stays in the inventory.
5. A player who logs in wearing blocked armor or holding a blocked weapon has it moved back into the
   inventory within a second, and nothing is lost. Check that logging in with blocked armor doesn't drop it
   or remove it (the game may check `AllowEquipItem` while loading a character).
6. Placing a blocked structure item, and a structure class in `BlockPlace`, is refused with the message.
   Items that place several structures are refused for every variant: e.g. each Cyber Structures fabricator
   size, and several pieces from a blocked ASR tier item.
   With a vanilla structure in `BlockPlace` (e.g. `Forge_C`), the Cyber Structures version of it is refused
   too, while a structure that isn't a child of a listed one still places.
7. `BlockCraft` items still work when used.
8. `CraftControl.Reload` after removing an entry makes the item work again at once.
9. Station recipes: a Fabricator-type station (CKF Tilt Hammer) no longer lists blocked recipes such as the
   Charge Lantern and Holo-Decoy Grenade, and a Chemistry Bench no longer lists Absorbent Substrate. Check a
   station built before the rule (opened after load) and a newly built one, and check again after a restart.
   Players' own engram lists are unchanged.
10. `AddEngrams`: a station gains the listed recipe (log: `Added N recipe(s) to <station>`), a player can craft
   it there, and it stays after a restart. Check a station built before the rule and a new one.

## Build

**Shared API checkout (optional):** the project builds against `extern\AseApi` by default. To build several plugins against one shared AseApi checkout instead, set the MSBuild property `AseApiDir` to that folder, for example in a `Directory.Build.props` placed above the repo; the submodule then doesn't need to be checked out.

Requirements: Visual Studio 2026 with the "Desktop development with C++" workload (v145 toolset), and Git.

AseApi is a git submodule at `extern\AseApi`. After cloning the repository:

```
git submodule update --init --recursive
```

Then open `CraftControl.sln`, select **Release / x64**, build. `ArkApi.lib` ships inside the AseApi repo
(`extern\AseApi\out_lib\`), so there is nothing to build or copy first.

No vcpkg packages are needed: ArkServerApi bundles the fmt copy its headers use.

The result is `out\CraftControl\`, containing `CraftControl.dll`, its `.pdb`, `PluginInfo.json`, `config.json`,
`config.commented.json` and `THIRD-PARTY-NOTICES.md`.

## Differences from the ASA build

- Hook names have no parameter list (ArkServerApi reads them from the server's PDB).
- `ServerRequestInventoryUseItem` has no hotbar slot parameter, and `IsAllowedToBuild` has fewer parameters.
- `UPrimalItem::StructureToBuild` is a plain class reference instead of a soft one.
- The log names players by SteamID64 instead of EOS ID.
- Hot reload uses the `.ArkApi` file extension.
- `src\CraftLogic.h`, `src\PluginGuards.h`, the tests and the configs are the same as the ASA build; keep them
  in sync.

## Install

**VC++ runtime:** built with the v145 toolset (Visual Studio 2026) and `_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR`, so it also runs on servers with an older Visual C++ runtime. If the server crashes inside `std::mutex` or reports a missing `msvcp140.dll` entry point after installing, install the current Visual C++ Redistributable (x64).

1. Copy the `out\CraftControl` folder to `ShooterGame\Binaries\Win64\ArkApi\Plugins\`. The folder and the DLL
   must keep the same name.
2. Edit `config.json`, then start the server.

To update a running server, drop the new build in as `CraftControl.dll.ArkApi` (the build produces that copy
too). If automatic plugin reloading is enabled in ArkApi's own `config.json`, ArkApi swaps it in.

## config.json

Comments are allowed. `configs\config.commented.json` has the same values with every setting explained.

| Setting | Default | Meaning |
|---|---|---|
| `General.Logging` | true | Log every refused craft, use, equip and placement (at most one line per player per cooldown). |
| `General.UnequipBlocked` | true | Once a second, move `Block` items out of online players' equipment slots and hands into their inventory. |
| `General.IncludeChildClasses` | true | A listed class also covers its child classes (mod variants of vanilla items and structures). false = exact classes only. |
| `General.RemoveStationRecipes` | true | Take recipes the map can't craft out of the recipe lists stations carry themselves. Structure inventories only; player engrams are never touched. |
| `General.LogPlacements` | false | Test aid: log every final placement check (structure, item placed from, consumed item, decision). Leave off on live servers. |
| `General.LogCrafts` | false | Test aid: log every craft request (item, inventory it was sent to, decision). Leave off on live servers. |
| `General.MessageCooldownSeconds` | 3 | 0 to 60. At most one message per player in this many seconds; 0 = every time. |
| `General.Messages.Craft` / `Use` / `Place` | see config | What players see. `{item}` is the item's name, `{map}` the map's name. Empty = no message. |
| `Global.Block` | [] | Item classes that can't be crafted, used, equipped or placed, on every map. |
| `Global.BlockCraft` | [] | Item classes that can't be crafted but still work, on every map. |
| `Global.BlockPlace` | [] | Placed-structure classes (as `DestroyAll` takes them) that can't be placed, on every map. |
| `Global.AddEngrams` | {} | Recipes to add to stations' own recipe lists: placed station class -> list of item paths (full path, e.g. `/Mod/Items/PrimalItem_X.PrimalItem_X`). Child stations are included when `IncludeChildClasses` is on. A recipe the map blocks is never added. |
| `Maps.<map>.Block` / `BlockCraft` / `BlockPlace` / `AddEngrams` | | The same lists for one map, added to `Global`. |

Class names can be written as `PrimalItemArmor_ClothShirt_C`, `PrimalItemArmor_ClothShirt` or the full
`Blueprint'/Game/.../PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt'` path. Item lists take the item
class; `BlockPlace` takes the class of the structure in the world (`StorageBox_Huge_C`, not
`PrimalItemStructure_StorageBox_Huge_C`). A structure item in `Block` also stops the structure it builds
being placed, so `BlockPlace` is only needed to name a structure directly.

An entry that isn't a class name, a setting that isn't known, or a value of the wrong type is skipped with a
warning in the log; the rest of the file still loads.

## Commands

Admin console commands (`cheat CraftControl.Status`); both also work over RCON.

| Command | What it does |
|---|---|
| `CraftControl.Status` | The map, the sections in force, rule counts, refusals since load and how many classes have been decided. |
| `CraftControl.Reload` | Re-reads `config.json` and applies it at once. A broken file keeps the old settings and reports the error. |

## Troubleshooting

- **The plugin doesn't load and the log names a hook:** a game update renamed or changed one of the hooked
  functions. All hooks are required; the plugin loads with all of them or none. Update AseApi and rebuild.
- **A rule does nothing:** check `CraftControl.Status` for the map name and section, and the log for
  `Config:` warnings. The class name must be the item's class (`..._C`), not its display name.
- **Placement isn't refused for a blocked structure item:** set `General.LogPlacements` to true, reload, place it
  again and read the `Placement:` line in the log: it names the structure, the item placed from and the item
  the structure consumes. If the item placed from shows `(no recent report)` and the consumed item isn't
  blocked, list the structure class in `BlockPlace` to block it by name instead.

## Tests

`tests\logic_tests.cpp` covers config parsing, class-name matching, map selection, decisions and messages. It
needs no game and no Windows. From a Visual Studio developer prompt in this folder:

```
cl /std:c++20 /EHsc /I extern\AseApi\version\Core\Public /I src tests\logic_tests.cpp
logic_tests.exe configs\config.json --shipped
logic_tests.exe configs\config.commented.json --shipped
```

## Files

| File | Purpose |
|---|---|
| `src\Main.cpp` | Hooks, the one-second timer (map detection, unequip sweep), commands. |
| `src\CraftLogic.h` | Config parsing, class-name matching, map selection, decisions, messages. No game dependencies; identical in the ASA build. |
| `src\PluginGuards.h` | RAII guards for hooks, commands and the timer (shared standard header). |
| `configs\config.json` | Default configuration. |
| `configs\config.commented.json` | The same configuration with every setting explained. |
| `configs\PluginInfo.json` | Plugin metadata read by ArkApi. |
| `tests\logic_tests.cpp` | Stand-alone tests for `CraftLogic.h` and the shipped config. |
| `extern\AseApi` | AseApi submodule the plugin builds against. |
