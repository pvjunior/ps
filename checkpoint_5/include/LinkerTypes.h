#pragma once

#include "LoaderTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// 1. Contrato geral do módulo e tipos de modificação/definição
enum class LinkModificationSign {
    Add,
    Subtract
};

struct LinkSymbolTerm {
    std::string symbol;
    LinkModificationSign sign = LinkModificationSign::Add;
};

struct LinkModification {
    ModificationRecord record;
    // Missing term means this M record adjusts the module's local address.
    std::optional<LinkSymbolTerm> term;
};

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

struct LinkModule {
    HeaderRecord header;
    std::vector<TextRecord> textRecords;
    std::vector<LinkDefinition> definitions;
    std::vector<LinkReference> references;
    std::vector<LinkModification> modificationRecords;
    EndRecord end;
    LoaderSourceLocation location;
};

// 2. Símbolos, posicionamento e plano da primeira passagem
struct LinkSymbol {
    std::string name;
    // Relative symbols store an image displacement; absolute symbols retain
    // their original absolute value.
    std::uint32_t value = 0;
    bool isAbsolute = false;
    std::size_t definingModuleIndex = 0;
    LoaderSourceLocation location;
};

using LinkSymbolTable = std::vector<LinkSymbol>;

// Coordinates for one module: imageOffset is the byte displacement from the
// beginning of the linked image. For original address P and module origin O,
// the corresponding image displacement is imageOffset + (P - O).
struct LinkModulePlacement {
    std::size_t moduleIndex = 0;
    std::uint32_t originalOrigin = 0;
    std::uint32_t imageOffset = 0;
    std::uint32_t programLength = 0;
    LoaderSourceLocation location;
};

struct LinkPlan {
    std::vector<LinkModulePlacement> modules;
    std::uint32_t totalLength = 0;
    std::optional<std::uint32_t> entryImageOffset;
    // nullopt requests relocatable output; an explicit value of zero requests
    // absolute output at address zero.
    std::optional<std::uint32_t> loadAddress;
    LinkSymbolTable symbols;
};

// 3. Resultados de cada etapa
struct LinkModuleParseResult {
    std::optional<LinkModule> module;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return module.has_value() && diagnostics.empty();
    }
};

struct LinkPassOneResult {
    std::optional<LinkPlan> plan;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return plan.has_value() && diagnostics.empty();
    }
};

struct LinkPassTwoResult {
    std::optional<ParsedObject> object;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return object.has_value() && diagnostics.empty();
    }
};