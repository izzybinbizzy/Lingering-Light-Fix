// Lingering Light Fix - the off-game tests (no game needed): the shared module's own checks (src/FloorLightChecks.h).
// Copyright (C) 2026 izzydoingit
// GPL-3.0-or-later; see LICENSE.
//
// build.bat builds and runs them (xmake target testfloor); the author's own build runs them again under clang's address and
// undefined-behavior checkers. The run fails when a check fails, AND when fewer checks ran than the shared kCount (a test that
// stopped part way proves nothing).

#include "FloorLightChecks.h"

#include <cstdio>

namespace
{
	int gFailed = 0;
	int gPassed = 0;

	void Check(bool a_ok, const char* a_what, int a_line)
	{
		if (a_ok) {
			++gPassed;
		} else {
			++gFailed;
			std::printf("FAIL line %d: %s\n", a_line, a_what);
		}
	}
}

int main()
{
	FloorLightChecks::Run(Check);
	const bool enough = gPassed + gFailed >= FloorLightChecks::kCount;
	std::printf("testfloor: %d passed, %d failed, %d checks (floor %d)%s\n", gPassed, gFailed, gPassed + gFailed, FloorLightChecks::kCount,
		enough ? "" : " - FEWER CHECKS RAN THAN THE FLOOR");
	return gFailed == 0 && enough ? 0 : 1;
}
