#pragma once

#include "LinkerTypes.h"

#include <string>

LinkModuleParseResult parseLinkModuleFile(const std::string& path);
LinkModuleParseResult parseLinkModuleText(
    const std::string& text,
    const std::string& sourceName = "<memory>");
