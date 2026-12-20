#pragma once
#include <string>
#include <vector>
#include <stdint.h>

// Quake-style search path filesystem: loose dirs + .pak archives.
// Later added paths take priority.
void FS_Init();
void FS_Shutdown();  // drops pack handles (ZIPReader refs must die before Godot does)
void FS_SetGameDir(const char *basedir, const char *game);
bool FS_LoadFile(const char *path, std::vector<uint8_t> &out);
bool FS_FileExists(const char *path);
std::vector<std::string> FS_ListFiles(const char *dir, const char *ext);
std::string FS_WriteDir();  // writable gamedir (absolute)
std::string FS_GameDirPath();  // absolute path of active game dir (for game DLL)
std::string FS_BaseDir();
