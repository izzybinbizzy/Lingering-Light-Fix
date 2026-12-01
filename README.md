# Lingering Light Fix - SKSE plugin

Copyright (C) 2026 izzydoingit. GPL-3.0-or-later, see `LICENSE`.

An engine fix for Skyrim: no plugin file, no scripts, no settings, nothing in the save.

## The bug
When a light leaves the scene (a torch put away, a spell's hand light gone, a character removed), the game erases it from
the scene's light list but leaves it on the light lists of the surfaces it lit; only the light's destructor clears those.
While anything else still holds the light, the floors and walls it touched keep drawing it.

## The fix
Two call hooks on the game's erase calls where a light leaves the scene (the per-light pass and the drain of the
RemoveLight queue). Before the erase, the game's own `BSLight::ClearGeometries` runs on each light being erased - the call
1.5.97's own light pass makes before its erase. Each site's bytes are read before anything is written: the game's call
onto the erase is hooked, another plugin's hook of that call is chained to, anything else leaves the game untouched and
says why in `LingeringLightFix.log`. Nothing runs while no light leaves the scene.

## Requires
SKSE and Address Library for SKSE Plugins. Skyrim 1.5.97, 1.6.1170 and 1.7.104, the builds whose call sites were read; any other
build loads, installs nothing and says why in its log. No VR build.

## Building
`build.bat` (git, xmake 3 and the Visual Studio C++ tools): CommonLib at the pinned commit, the DLL, then the off-game
tests (`tests/testfloor.cpp`, the game-free reading of a call site in `src/FloorLightMath.h`).
