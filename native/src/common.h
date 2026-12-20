#pragma once

#include "q2/q2types.h"
#include <setjmp.h>
#include <string>
#include <vector>
#include <functional>

// ---- printing / errors ----------------------------------------------------
// Com_Printf/Com_WPrintf are macros over Com_LPrintf (shared.h); Com_Error is declared there too.
void Com_DPrintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

typedef void (*print_hook_t)(const char *text);
void Com_SetPrintHook(print_hook_t hook);

// Com_Error longjmps here. Every entry point from the Godot side into the
// engine (frame, command execution) sets this up with COM_TRY.
extern jmp_buf *com_abortframe;
extern char com_errormsg[MAX_STRING_CHARS];
extern int com_errorcode;

// ---- strings --------------------------------------------------------------
// Q_strlcpy, Q_stricmp, COM_Parse, va, Info_ValueForKey... come from shared.h/shared.c
std::string Info_Value(const char *s, const char *key);
void Info_SetValue(std::string &s, const char *key, const char *value);

// ---- commands -------------------------------------------------------------
typedef std::function<void()> xcommand_t;
void Cmd_AddCommand(const char *name, xcommand_t fn);
void Cmd_RemoveCommand(const char *name);
bool Cmd_Exists(const char *name);
void Cmd_TokenizeString(const char *text, bool macro_expand);
int Cmd_Argc();
char *Cmd_Argv(int n);
char *Cmd_Args();        // all args from 1
char *Cmd_ArgsFrom(int n);
void Cmd_ExecuteString(const char *text);
std::vector<std::string> Cmd_CompleteCommand(const char *partial);

// forwards unknown commands (to the server/game as a client command)
typedef bool (*cmd_forward_t)(const char *text);
void Cmd_SetForwardHook(cmd_forward_t fn);

void Cbuf_AddText(const char *text);
void Cbuf_InsertText(const char *text);
void Cbuf_Execute();

// ---- cvars ----------------------------------------------------------------
cvar_t *Cvar_Get(const char *name, const char *value, int flags);
cvar_t *Cvar_Find(const char *name);
cvar_t *Cvar_Set(const char *name, const char *value);
cvar_t *Cvar_ForceSet(const char *name, const char *value);
cvar_t *Cvar_FullSet(const char *name, const char *value, int flags);
void Cvar_SetValue(const char *name, float value);
float Cvar_VariableValue(const char *name);
const char *Cvar_VariableString(const char *name);
bool Cvar_Command();  // handles "cvarname [value]"
std::string Cvar_Userinfo();
std::string Cvar_Serverinfo();
void Cvar_GetLatchedVars();
void Cvar_WriteArchive(std::string &out);
extern cvar_t *cvar_vars;

void Cmd_Init();
void Cvar_Init();

// ---- tagged memory for the game ------------------------------------------
void *Z_TagMalloc(unsigned size, unsigned tag);
void Z_Free(void *ptr);
void Z_FreeTags(unsigned tag);

// ---- misc -----------------------------------------------------------------
double Sys_Milliseconds();
