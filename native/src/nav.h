#pragma once
// Rerelease bot/monster navigation: port of q2repro src/server/nav.c.
// Loads bots/navigation/<map>.nav (KEX "NAV3" format) and answers
// gi.GetPathToGoal with A* over its nodes.
#include "q2/q2types.h"

void Nav_Init();
void Nav_Load(const char *map_name);
void Nav_Unload();
void Nav_Frame();  // before each game frame: conditional nodes (doors, hazards)
bool Nav_GetPathToGoal(const PathRequest *request, PathInfo *info);
void Nav_RegisterEdict(const edict_t *e);
void Nav_UnRegisterEdict(const edict_t *e);
