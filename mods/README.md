# Mods

Game modifications, quality-of-life enhancements, and balance adjustments distributed to players through the launcher manifest.

The compiled mod binaries are not tracked in this repository; they are hosted in the portal's `updates/` directory and synchronized automatically to game clients by the launcher. This directory maintains mod configuration files, source scripts, and operational documentation.

## Mod Execution Scopes

In Dungeon Siege multiplayer, mods operate in two distinct scopes:
- **Client-Side Only:** Interface hooks (DLLs), UI layouts, and art assets that affect local presentation. The headless dedicated server does not require or execute these.
- **Server & Client (Synchronized):** Content database modifications (`world/contentdb/`), spell scripts (`.skrit`), and drop tables that alter game simulation. These **must be present on both the server host and player clients** to maintain deterministic simulation, spell durations, and loot generation.

## Active Mods

The following mods are currently delivered to players via the update manifest:

| Mod | Distributed File | Target Location | Scope | Description |
|---|---|---|---|---|
| **Ground Tooltip** | `groundtooltip_loa.dsdll`, `groundtooltip.ini` | Root (`DSLOA.exe` folder) | Client-Only | Shows item tooltips when hovering over ground item labels. |
| **Buffed Spells** | `Buffed Spells.dsres` | `DSLOA/` | Server & Client | Extends buff durations to 30 minutes, tunes spell balancing, and improves orb spell replacement. |
| **Unlocked Loot** | `Unlocked Loot.dsres` | `DSLOA/` | Server & Client | Restores 80+ cut and bugged weapons and armor pieces to monster drop tables. |
| **Difficulty Patch** | `DS1_Difficulty_Patch.dsres` | `DSLOA/` | Server & Client | Adjusts multiplayer encounter scaling and difficulty progression. |
| **Clone Duping Fix** | `Clone Item Duping Fix.dsres` | `DSLOA/` | Server & Client | Fixes multiplayer item and gold duplication exploit on Clone spell death. |
| **UberUI** | `UberUI_LoA_v0.02.dsres` | `DSLOA/` | Client-Only | Quality-of-life interface tweaks and layout improvements for Legends of Aranna. |
| **Character Abilities & Shared Stash UI** | `Z_CharacterAbilities_UI.dsres` | `DSLOA/` | Server & Client | Top-left HUD action dock with Q/W/E/R ability buttons, cooldown indicators, and Shared Stash button (golden star key). |
| **BuffUI** | `BufUI_LoA_v3.00.dsres` (or integrated in `Z_CharacterAbilities_UI.dsres`) | `DSLOA/` | Client-Only | Real-time active buffs monitoring panel with dynamic 12-24 slot expansion, duration sorting, custom MMO buffs (Aegis of Renewal), and single-press hotkey toggle (`Shift+;`). |
| **Fairy Companion Fix** | `fairyfix.dsres` | `Resources/` | Server & Client | Fixes pathing and state issues for fairy companion summons. |
| **SeeFar ResolutionFix** | `sf_ResolutionFix.dsres` | `Resources/` | Client-Only | Corrects paperdoll positions and interface scaling at high modern resolutions. |
| **Legends of Aranna World Expansion** | `Z_LoA_Expansion.dsres` | `DSLOA/` | Server & Client | Adds Legends of Aranna regions, shops, quests, lore, and bugfixes to Utraean Peninsula. |
| **Halloween MMO Package** | `Halloween MMO package.dsres` | `DSLOA/` | Server & Client | Seasonal Halloween event items and textures (enabled during Halloween). |
| **Christmas MMO Package** | `Christmas MMO package.dsres` | `Resources/` | Server & Client | Seasonal Christmas winter terrain, trees, Santa NPC skin, and snow moods for Utraean Peninsula & LoA (enabled during the holidays). |

## Ground Tooltip 1.2.0

Shows the normal item tooltip when the mouse is over an item label on the ground, with fixes for stuck overmap tooltips and stale red hover labels after opening the map or inventory.

| | |
|---|---|
| Files | `groundtooltip_loa.dsdll`, `groundtooltip.ini` |
| Installed to | the game folder, beside `DSLOA.exe` |
| Requires | Legends of Aranna 1.50 (the standalone 1.11 executables are not supported) |
| Toggle | numpad `*` cycles always on, inventory only, off |
| Per-player settings | `Documents\Dungeon Siege LOA\groundtooltip.ini` (state/log in `%LOCALAPPDATA%\GroundTooltip`) |

`groundtooltip.ini` in the game folder is the shipped default and is copied to `Documents\Dungeon Siege LOA\groundtooltip.ini` on first run (existing 1.1.2 settings from `Documents\Dungeon Siege` are migrated automatically); the mod does not write back to the game-folder copy, so the launcher will not re-download it on every run.

Version 1.2.0 adds optional ground-modifier visibility settings (`ShowGroundModifiers=true` and `HideNeverPickedUpModifiers=false`, preserving full ground tooltips by default). `HideNeverPickedUpModifiers` uses the engine's native item identification flag without altering save formats.

The distributed archive contains two builds of the DLL. The one at the archive root is the correct one for this deployment; the build under `DSLOAMod\` is for installs driven by `DSLOAMod.exe`, which this stack does not use.

Verified alongside SiegeHost 1.5.34: all 7/7 hooks install cleanly with zero hook conflicts, a client joins and plays normally, and no SiegeHost feature is affected.

## Buffed Spells (Spell Duration & Balance Overhaul)

Extends Nature Magic and Combat Magic buff durations, tunes non-buff spells, and adjusts orb spell replacement behavior.

| | |
|---|---|
| Files | `Buffed Spells.dsres` (distributed binary), sources in `buffedspells/` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Spell duration rebalance and orb replacement logic |

Replaces default short spell buff durations (typically 30-60 seconds) with extended durations to reduce repetitive buff recasting during exploration and multiplayer sessions.

The mod includes:
- `spell_orb.skrit`: Component script ensuring newly cast orb spells replace active ones.
- `spl_spell.gas` & `dsx_spl_spell.gas`: Spell template definitions updating duration parameters across base game and expansion buff spells.

The compiled `.dsres` archive is distributed to players via the launcher update manifest. Source scripts and templates are preserved in `buffedspells/` for review and maintenance.

## Unlocked Loot

Restores unused, cut, and bugged items into the active game drop tables.

| | |
|---|---|
| Files | `Unlocked Loot.dsres` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Drop table and pcontent template assignments |

Restores over 80 weapons, armor pieces, shields, and jewelry items that existed in the game assets but were never assigned to drop containers or enemy loot lists in retail Legends of Aranna. 

The mod integrates these items seamlessly into the world's standard progression curves, allowing them to drop naturally from monsters, chests, and breakables in both single-player and multiplayer sessions without altering base weapon damage formulas.

## DS1 Difficulty Patch

Rebalances multiplayer monster scaling and party difficulty curves.

| | |
|---|---|
| Files | `DS1_Difficulty_Patch.dsres` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Multiplayer world monster health, damage, and armor formulas |

Vanilla Dungeon Siege multiplayer scaling increases monster health and damage aggressively as additional players join, frequently causing sharp difficulty spikes or turning encounters into tedious damage sponges.

This patch smooths the scaling curves, ensuring multiplayer encounters remain challenging yet fair for varying group sizes and solo adventurers exploring multiplayer maps.

## Clone Item Duping Fix

Fixes the item and gold duplication exploit associated with the Combat Magic Clone spell in multiplayer.

| | |
|---|---|
| Files | `Clone Item Duping Fix.dsres` (distributed binary), sources in `clonedupingfix/` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Server & Client (`spell_summon_clone.skrit`) |

In retail Legends of Aranna multiplayer, when a summoned character clone is killed by enemies, hazards, or PvP, the game engine treated the death like an actor demise and dropped all duplicated inventory items, equipped weapons, armor, and gold onto the ground as real, permanent loot.

This fix modifies `spell_summon_clone.skrit`:
- Zeroes clone gold upon summoning to prevent gold duplication.
- Prevents redundant duplicate cloning of equipped hand and spellbook slots.
- Actively tracks all temporary cloned items in the clone's inventory upon creation.
- Intercepts clone death (`WE_KILLED`) and expiration events to immediately delete all temporary cloned items before the death-drop loot system can spawn them in the world.

## UberUI (Legends of Aranna)

Interface enhancements and quality-of-life UI improvements.

| | |
|---|---|
| Files | `UberUI_LoA_v0.02.dsres` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | In-game HUD, party status panels, and UI layout definitions |

Provides interface refinements specifically tailored for Legends of Aranna:
- Enhanced health and mana bar visibility with clearer text readouts.
- Improved party member status frame alignment and buff icon positioning.
- Cleaner inventory grid rendering and compact spellbook slot borders.

## Character Abilities & Shared Stash UI

Top-left HUD action dock with Q/W/E/R ability buttons, cooldown indicators, and Shared Stash button.

| | |
|---|---|
| Files | `Z_CharacterAbilities_UI.dsres` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Top-left HUD action bar, cooldown sweeps, Shared Stash button, BuffUI data bar integration |

Provides the integrated MMO HUD controls:
- **Action Dock:** 4 dedicated ability slots docked directly beside the active weapon slots panel in the top-left HUD ([Q] Whirling Cleave, [W] Shrapnel Blast, [E] Aegis of Renewal, [R] Flame Nova).
- **Cooldown Sweeps & Counters:** Real-time radial cooldown sweep animations and countdown second timers driven by SiegeHost C++.
- **Shared Stash Button:** Golden Star Key icon (`b_gui_ig_i_it_key-star`) positioned beside ability slots to quickly access the account-wide shared stash (`/stash`).
- **Illuminated Highlights:** Golden hover highlight frames matching the weapon dock theme.
- **Unified Package:** Bundles the clean BuffUI panel layout, data bar toggle button, and user education tooltips.

## BuffUI (Active Buffs Monitor)

Real-time active buffs monitoring panel with dynamic slot expansion and duration sorting.

| | |
|---|---|
| Files | `BufUI_LoA_v3.00.dsres` (or integrated in `Z_CharacterAbilities_UI.dsres`) |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Client-Only UI & Native SiegeHost Memory Driver |

Displays the player's active spell buffs, potion effects, and custom MMO blessings in a clean, readable on-screen panel:
- **Dynamic Slot Expansion:** Shows 12 buff icon slots by default, dynamically expanding to 24 slots when additional buffs are active, and collapsing back to 12 as they expire.
- **Duration-Based Sorting:** Buffs expiring soonest appear first for immediate combat awareness.
- **Dual Display Modes:**
  - **Icon View (Default):** Compact spell icons with `mm:ss` countdown timers (turning red when 10 seconds or less remain; `99:++` for buffs >100 min).
  - **Text View:** Comprehensive spell descriptions with `h:mm:ss` timers. Right-click the data bar button to switch views.
- **Native C++ Engine (SiegeHost):** Driven directly from client memory in `characterabilities.cpp`, eliminating legacy Skrit overrides and avoiding network message floods (`GameAuditor.RCSet`).
- **MMO Integration:** Supports custom buffs like Aegis of Renewal (+Armor), displays the player's true character name, plays native UI audio (`s_e_gui_element_small`) on open/close, and toggles cleanly with single-press `Shift + ;`.

## Fairy Companion Fix

Resolves pathing and animation state freezes for summoned fairy companions.

| | |
|---|---|
| Files | `fairyfix.dsres` |
| Installed to | `Resources/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Fairy actor templates and companion behavior state logic |

In retail Dungeon Siege, Nature Magic fairy summons could freeze permanently in mid-air, enter an unrecoverable animation loop, or crash the game client when transitioning between world cells or teleporting.

This fix patches the fairy actor state machine so summoned fairies follow the caster reliably across elevator transitions, regional boundaries, and town portals.

## SeeFar ResolutionFix

Corrects widescreen interface scaling and paperdoll alignment at modern display resolutions.

| | |
|---|---|
| Files | `sf_ResolutionFix.dsres` |
| Installed to | `Resources/` |
| Requires | Legends of Aranna 1.50 |
| Scope | UI configuration and inventory paperdoll coordinates |

The retail game interface was built for 4:3 resolutions (up to 1024x768). Running at modern 16:9 or 16:10 resolutions (such as 1920x1080 or 2560x1440) causes paperdoll alignment offsets and inventory screen placement bugs.

`sf_ResolutionFix` (part of the SeeFar mod suite) corrects the paperdoll anchor coordinates and layout parameters across all playable character races, ensuring inventory screens render properly at high widescreen resolutions.

## Legends of Aranna World Expansion

Integrates the Legends of Aranna stronghold and Great Clock endgame regions, templates, shops, quests, and world locations directly into the multiplayer Utraean Peninsula map (`multiplayer_world`).

| | |
|---|---|
| Files | `Z_LoA_Expansion.dsres` (`priority=0x5500`, built by `loa-expansion/build_loa_expansion.py`) |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Map regions (`a8_*`, `a9_*`, `oasis` foyer), remapped templates & NPC shops, quests, start positions, elevators, moods, siege nodes |

Combines remapped templates, 10 LoA regions plus the oasis connection foyer, world locations, start positions, quests, stitch index entries, elevators, moods, and siege node definitions without modifying stock retail `.dsmap`/`.dsres` archives, with end-to-end VFS verification in `loa-expansion/validate_loa_expansion.py`.

## Halloween MMO Package

Seasonal Halloween package, enabled during Halloween.

| | |
|---|---|
| Files | `Halloween MMO package.dsres` (distributed binary), template source in `halloween/` |
| Installed to | `DSLOA/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Server & Client (pumpkin helmet templates, meshes, icons, and Halloween monster textures) |

Contains the pumpkin helmet templates, meshes, and inventory icons for playable races along with Halloween monster textures. The event itself is enabled during Halloween, and the item package stays distributed so Halloween cosmetics continue to display properly outside the event.

## Christmas MMO Package

Seasonal Christmas & winter environmental theme, enabled during the holidays.

| | |
|---|---|
| Files | `Christmas MMO package.dsres` (`priority=0x5600`, distributed binary) |
| Installed to | `Resources/` |
| Requires | Legends of Aranna 1.50 |
| Scope | Server & Client (winter terrain/tree textures, non-interactive Christmas tree/lamp/statue overrides, Santa NPC skin for Jeriah, and merged Utraean Peninsula + LoA snow moods) |

Applies snow terrain, winter trees, Christmas trees, snow weather moods across Utraean Peninsula and outdoor Legends of Aranna regions (preserving all 216 LoA mood definitions from `Z_LoA_Expansion.dsres`, keeping stock `a8_*`/`a9_*` Stronghold & Great Clock interior/courtyard moods), and a Santa Claus outfit for Jeriah. Contains no wearable items, spells, or pcontent changes, so it can be cleanly removed after the holiday season without affecting character saves or shared stashes.

