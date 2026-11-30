#include "LinkerObjectParser.h"

#include "ObjectParser.h"

#include <charconv>
#include <fstream>
#include <string_view>
#include <utility>

namespace {

constexpr std::size_t symbolWidth = 6;
constexpr std::size_t definitionWidth = symbolWidth + 6;
constexpr std::size_t localModificationWidth = 9;

enum class ModulePhase { BeforeHeader, Declarations, Body, AfterEnd };

void uppercase(std::string& name) {
    for (char& character : name) {
        if (character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
    }
}

std::string readSymbol(std::string_view field) {
    const auto last = field.find_last_not_of(' ');
    if (last == std::string_view::npos) {
        return {};
    }

    field = field.substr(0, last + 1);
    for (const unsigned char character : field) {
        if (character <= ' ' || character == 0x7F) {
            return {};
        }
    }

    std::string symbol(field);
    uppercase(symbol);
    return symbol;
}

const char* readDefinitions(std::string_view line, const LoaderSourceLocation& location,
                            std::vector<LinkDefinition>& definitions) {
    auto fields = line.substr(1);
    const bool absolute = fields.size() == definitionWidth + 1 && fields.back() == 'A';
    if (absolute) {
        fields.remove_suffix(1);
    }
    if (fields.empty() || fields.size() % definitionWidth != 0) {
        return "invalid D record: expected name and hexadecimal value";
    }

    for (; !fields.empty(); fields.remove_prefix(definitionWidth)) {
        auto name = readSymbol(fields.substr(0, symbolWidth));
        if (name.empty()) {
            return "invalid D record: missing or malformed symbol name";
        }

        std::uint32_t value = 0;
        const char* start = fields.data() + symbolWidth;
        const char* end = fields.data() + definitionWidth;
        const auto parsed = std::from_chars(start, end, value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return "invalid D record: expected hexadecimal value";
        }
        definitions.push_back({std::move(name), value, absolute, location});
    }
    return nullptr;
}

const char* readReferences(std::string_view line, const LoaderSourceLocation& location,
                           std::vector<LinkReference>& references) {
    auto fields = line.substr(1);
    if (fields.empty() || fields.size() % symbolWidth != 0) {
        return "invalid R record: expected six characters per symbol";
    }

    for (; !fields.empty(); fields.remove_prefix(symbolWidth)) {
        auto name = readSymbol(fields.substr(0, symbolWidth));
        if (name.empty()) {
            return "invalid R record: missing or malformed symbol name";
        }
        references.push_back({std::move(name), location});
    }
    return nullptr;
}

std::optional<LinkSymbolTerm> readTerm(std::string_view suffix) {
    if (suffix.size() != symbolWidth + 1 || (suffix.front() != '+' && suffix.front() != '-')) {
        return std::nullopt;
    }

    auto symbol = readSymbol(suffix.substr(1));
    if (symbol.empty()) {
        return std::nullopt;
    }
    const auto sign = suffix.front() == '+' ? LinkModificationSign::Add
                                           : LinkModificationSign::Subtract;
    return LinkSymbolTerm{std::move(symbol), sign};
}

} // namespace

LinkModuleParseResult parseLinkModuleText(const std::string& text, const std::string& sourceName) {
    LinkModuleParseResult result;
    LinkModule module;
    module.location = {sourceName, 0};

    std::string legacyText;
    legacyText.reserve(text.size());
    std::vector<std::string_view> originalLines;
    std::vector<std::optional<LinkSymbolTerm>> modificationTerms;
    auto phase = ModulePhase::BeforeHeader;

    // Keep one line per input record so the legacy parser reports source coordinates.
    for (std::string_view remaining(text); !remaining.empty();) {
        const auto newline = remaining.find('\n');
        auto legacyLine = remaining.substr(0, newline);
        remaining.remove_prefix(newline == std::string_view::npos ? remaining.size() : newline + 1);

        auto line = legacyLine;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        originalLines.push_back(line);
        const auto lineNumber = static_cast<std::uint32_t>(originalLines.size());
        const auto diagnose = [&](const char* message) {
            result.diagnostics.push_back({{sourceName, lineNumber}, message, std::string(line)});
        };

        if (!line.empty()) {
            const char record = line.front();
            if (record == 'H' && phase == ModulePhase::BeforeHeader) {
                phase = ModulePhase::Declarations;
            } else if (record == 'E' && phase != ModulePhase::BeforeHeader) {
                phase = ModulePhase::AfterEnd;
            } else if ((record == 'T' || record == 'M') && phase == ModulePhase::Declarations) {
                phase = ModulePhase::Body;
            }

            const bool declaration = record == 'D' || record == 'R';
            if (declaration && (phase == ModulePhase::Declarations || phase == ModulePhase::Body)) {
                if (phase == ModulePhase::Body) {
                    diagnose("D and R records must precede T and M");
                } else {
                    const LoaderSourceLocation location{sourceName, lineNumber};
                    const char* error = record == 'D'
                        ? readDefinitions(line, location, module.definitions)
                        : readReferences(line, location, module.references);
                    if (error != nullptr) {
                        diagnose(error);
                    }
                }
                legacyLine = line.substr(0, 0);
            } else if (record == 'M' && phase == ModulePhase::Body) {
                std::optional<LinkSymbolTerm> term;
                if (line.size() > localModificationWidth) {
                    term = readTerm(line.substr(localModificationWidth));
                    if (!term) {
                        diagnose("invalid M record: expected sign and six-character symbol field");
                    }
                    legacyLine = line.substr(0, localModificationWidth);
                }
                modificationTerms.push_back(std::move(term));
            }
        }

        legacyText.append(legacyLine);
        legacyText.push_back('\n');
    }

    auto parsed = parseObjectText(legacyText, sourceName);
    for (auto& diagnostic : parsed.diagnostics) {
        if (diagnostic.where.line != 0) {
            diagnostic.originalText = originalLines[diagnostic.where.line - 1];
        }
        result.diagnostics.push_back(std::move(diagnostic));
    }
    if (!result.diagnostics.empty()) {
        return result;
    }

    auto& object = *parsed.object;
    module.header = std::move(*object.header);
    uppercase(module.header.programName);
    module.textRecords = std::move(object.textRecords);
    module.end = std::move(*object.end);
    module.modificationRecords.reserve(object.modificationRecords.size());
    for (std::size_t index = 0; index < object.modificationRecords.size(); ++index) {
        auto& record = object.modificationRecords[index];
        record.originalText = originalLines[record.location.line - 1];
        module.modificationRecords.push_back({std::move(record), std::move(modificationTerms[index])});
    }
    result.module = std::move(module);
    return result;
}

LinkModuleParseResult parseLinkModuleFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {std::nullopt, {{{path, 0}, "could not open object file", {}}}};
    }

    std::string text;
    char buffer[4096];
    while (input.read(buffer, sizeof(buffer))) {
        text.append(buffer, sizeof(buffer));
    }
    if (input.bad() || !input.eof()) {
        return {std::nullopt, {{{path, 0}, "could not read object file", {}}}};
    }
    text.append(buffer, static_cast<std::size_t>(input.gcount()));

    return parseLinkModuleText(text, path);
}
