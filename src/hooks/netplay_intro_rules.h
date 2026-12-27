/* The fighters' intros before an online fight: may the skip count in this update? Plain C, no game memory
 * (tests/unit/test_netplay_intro_native.py).
 *
 * CLogic's state 3 (sub_000898E0) plays the fighters' intro scenes one after the other. It only lines up the next one in
 * an update in which the current one ran and was not skipped. A skip in a scene's very first update ends the state with
 * the next fighter's scene never made: that fighter keeps another pose on that PC alone, and the positions part a few
 * seconds into the fight. So a press counts from the scene's second update on. */
#ifndef NETPLAY_INTRO_RULES_H
#define NETPLAY_INTRO_RULES_H
#include <stdint.h>

#define INTRO_SCENE_RAN  4u     /* the scene's flags +0x0: sub_000A2EA0 sets it whenever the scene ran an update */
#define INTRO_HOLD_MAX   60u    /* updates with a loaded scene that never says so; then the skip counts as before */

/* One update of state 3. *held: the updates held so far for this scene (0 for a new one). 1: no press counts in this
 * update. A scene still loading (`loaded` 0) takes no skip in the title either, so holding costs nothing there, but its
 * first update can come within this very call. */
static int intro_hold_press(uint32_t *held, uint32_t scene_flags, int loaded)
{
    if (scene_flags & INTRO_SCENE_RAN) { *held = 0; return 0; }
    if (!loaded) return 1;
    if (*held >= INTRO_HOLD_MAX) return 0;
    ++*held;
    return 1;
}
#endif
