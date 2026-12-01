# Lingering Light Fix - SKSE plugin source

Copyright (C) 2026 izzydoingit. GPL-3.0-or-later, see `LICENSE`.

The source of an engine fix for Skyrim. The fix lives inside the author's five lighting mods and is offered to aers' Engine
Fixes as a pull request; it has no download of its own. The repository holds it as a working SKSE plugin, its off-game
tests and a debugging logger. No plugin file, no scripts, no settings, nothing in the save.

## The bugs
- When a light leaves the scene (a torch put away, a spell's light gone, a character removed), the game erases it from the
  scene's light list but leaves it on the light lists of the surfaces it lit; only the light's destructor clears those.
  While anything else still holds the light, the floors and walls it touched keep drawing it.
- When a character's body goes mid-cast (a summon running out, a Disable, its cell unloading), its magic caster keeps the
  casting light in the scene, lighting the ground where nobody stands.

## The fixes
- Call hooks on the game's array erase where a light leaves the scene: the drain of the RemoveLight queue on every build,
  and the per-light pass on 1.6.1170 and 1.7.104 (on 1.5.97 that pass erases through a call that clears first). Before
  the erase, the game's own `BSLight::ClearGeometries` runs on each light being erased - the call 1.5.97's own light pass
  makes before its erase. Each site's bytes are read before anything is written: the game's call onto the erase is hooked,
  another plugin's hook of that call is chained to, anything else leaves the game untouched and says why in
  `LingeringLightFix.log`. Another copy of this module already in the game (an older build of one of the author's mods)
  is left to do the work.
- `Character`'s `Set3D` (vtable slot 0x6C): when a character's 3D is let go while one of its casters still holds a casting
  light, one main-thread task takes that light out of the scene and the caster lets go of it - unless the body is back by
  then with the caster holding the light again. Nothing is held across a save load.
- At each save, one log line counts the lights taken off the floors and the casting lights put out since the last save.

## Game builds
Built on SKSE and Address Library for SKSE Plugins. Skyrim 1.5.97, 1.6.1170 and 1.7.104, the builds whose code was read in
their own exe; on any other build the plugin loads, installs no hook, makes no Address Library lookup and says why in its
log. No VR build: on Skyrim VR a box names the problem and the plugin stays off.

## Building
`build.bat` (git, xmake 3 and the Visual Studio C++ tools): CommonLib at the pinned commit, the DLL, then the off-game
tests (`tests/testfloor.cpp`: the game-free reading of a call site and the per-build offsets in `src/FloorLightMath.h`,
checked by `src/FloorLightChecks.h`), then the logger below.

## Lingering Light Logger (`logger/`)
A debugging plugin for this fix, built from `logger/` (its own xmake project; `build.bat` builds it on the same CommonLib
checkout). It is no download: when a player reports a light left on the floors, it is built from `logger/` and sent. After
every plugin has loaded it hooks the same two erase calls, in front of the fix, and the light classes' destructors, and
writes `LingeringLightLogger.log`: each light the scene drops while surfaces still list it and something else still holds
it for half a second or more - its name, its node, the reference and plugin it belongs to, its place, radius and color,
how many surfaces listed it - with how long it stayed and the modules on the call stack that let go of it; at each save,
the lights still held. It changes nothing in the game, but adds work to each removal of a light something still holds
(the description is written there), so it is installed only while a report is looked into. The same game builds as the
fix.
