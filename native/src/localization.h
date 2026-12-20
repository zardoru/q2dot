#pragma once
// Rerelease localization (port of q2repro common/loc.c): "$key" strings from
// localization/loc_<language>.txt, formatted fmt-style with {} / {N} arguments.
#include <string>
#include <vector>

void Loc_Init();
void Loc_ReloadFile();
// allow_in_place: strings without '$' that contain {} are formatted too
std::string Loc_Localize(const char *base, bool allow_in_place = false, const char **args = nullptr, size_t num_args = 0);
