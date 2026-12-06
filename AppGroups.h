#pragma once
#include <unordered_map>
#include "LiveApps.h"

using AppParents = std::unordered_map<std::wstring, AppUsage>;

AppParents discover_app_parents();
