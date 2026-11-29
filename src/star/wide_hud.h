#pragma once

// STAR 2026-11-29: the HUD in widescreen. The game's 16:9 mode leaves its 2D alone, so shown at 16:9 the HUD, the
// menus and the text come out a third wider (game_fixes.cpp, screenModeHook). Here the 2D that the VU1 programs send
// (PATH1) is put back in proportion on its way to the renderer.
namespace star
{
    // After installShadowVolumes (whose test filter, when it is on, is kept and called first).
    void installWideHud();
}
