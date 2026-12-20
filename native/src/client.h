#pragma once
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/node3d.hpp>

void CL_Init();
void CL_Shutdown();
void CL_Disconnect();
void CL_SendCommand(double delta);  // physics tick: build + send usercmd
void CL_ReadPackets();              // physics tick: parse server messages
void CL_Frame(double delta);        // render frame
bool CL_HandleInput(const godot::Ref<godot::InputEvent> &ev);
void CL_SetView(godot::Node3D *view);
void CL_ConsoleToggled(bool open);
void CL_WriteConfig();
const char *CL_DefaultBinds();
void CL_ClearKeyStates();  // release every held +button (focus loss, console)
