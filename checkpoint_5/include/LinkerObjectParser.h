#pragma once

#include "LoaderTypes.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct LinkDefinition {
    std::string name;
    std::uint32_t value = 0;
    bool isAbsolute = false;
    LoaderSourceLocation location;
};

struct LinkReference {
    std::string name;
    LoaderSourceLocation location;
};

enum class LinkModificationSign { Add, Subtract };

struct LinkSymbolTerm {
    std::string symbol;
    LinkModificationSign sign = LinkModificationSign::Add;
};

struct LinkModification {
    ModificationRecord record;
    std::optional<LinkSymbolTerm> term;
};

struct LinkModule {
    HeaderRecord header;
    std::vector<TextRecord> textRecords;
    std::vector<LinkDefinition> definitions;
    std::vector<LinkReference> references;
    std::vector<LinkModification> modificationRecords;
    EndRecord end;
    LoaderSourceLocation location;
};

struct LinkModuleParseResult {
    std::optional<LinkModule> module;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return module.has_value() && diagnostics.empty();
    }
};

LinkModuleParseResult parseLinkModuleFile(const std::string& path);
LinkModuleParseResult parseLinkModuleText(const std::string& text,
                                         const std::string& sourceName = "<memory>");
