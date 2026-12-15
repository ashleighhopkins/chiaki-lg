#pragma once

#include "pairing.h"
#include "ui.h"

// Caller enables pad menu keys and owns persistence of the successful result.
// Back cancels (QUIT), window close returns ERROR. No account ID is rendered.
UIResult ui_pair_console(SDL_Renderer *r, const char *account_b64, const char *initial_host,
                         const char *profile_label, PairingResult *out);
