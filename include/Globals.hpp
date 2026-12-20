#pragma once

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>

inline HANDLE PHANDLE = nullptr;

inline SP<Config::Values::CColorValue>  g_pLockColor;
inline SP<Config::Values::CStringValue> g_pLockText;
inline SP<Config::Values::CStringValue> g_pAutoLockClasses;
inline SP<Config::Values::CIntValue>    g_pInactivityTimeout;
inline SP<Config::Values::CStringValue> g_pPromptBinary;
inline SP<Config::Values::CBoolValue>   g_pDebug;
