#pragma once

#include "LinkerTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

LinkPassTwoResult runLinkPassTwo(const std::vector<LinkModule>& modules,
                                const LinkPlan& plan,
                                std::optional<std::uint32_t> loadAddress);
