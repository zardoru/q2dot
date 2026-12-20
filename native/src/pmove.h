#pragma once
// Player movement: q2repro's vanilla (game3) pmove, vendored as C in shared_c/.
// Pmove() takes the rerelease pmove_t and runs the vanilla code on converted state,
// quirks included; game3_PmoveOld() is the raw game3 entry used by the proxy.
#include "q2/q2types.h"
extern "C" {
#include "common/pmove.h"
#include "shared/game3_shared.h"
#include "common/game3_pmove.h"
}
