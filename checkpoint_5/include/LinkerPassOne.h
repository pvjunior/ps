#pragma once

#include "LinkerTypes.h"

#include <vector>

LinkPassOneResult runLinkPassOne(const std::vector<LinkModule>& modules);
