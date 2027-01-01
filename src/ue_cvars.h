// UEShaderCache - Unreal Engine console variable injection
#pragma once
#include "common.h"
#include "engine_ini.h"

namespace usc::ue {
// Writes the PSO-cache / precompile / streaming CVars into the user's Engine.ini.
// Returns true if the file was written or already up to date.
bool InjectCVars();
// Takes our settings back out of Engine.ini (used when the feature or plugin is disabled).
void RemoveCVars();
// Adds, updates or (with an empty list) removes our settings in one Engine.ini.
bool ApplyEngineIni(const std::wstring& iniPath, const std::vector<ini::KV>& cvars, const std::string& comment);
}
