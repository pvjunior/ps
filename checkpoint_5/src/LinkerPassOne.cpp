#include "LinkerPassOne.h"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t kAddressSpaceLimit = 0x1000000ULL;
constexpr std::uint64_t kMaximumHexValue = 0xFFFFFFULL;

void addDiagnostic(LinkPassOneResult& result,
                   const LoaderSourceLocation& where,
                   const std::string& message,
                   const std::string& originalText = {}) {
    result.diagnostics.push_back(LoaderDiagnostic{where, message, originalText});
}

struct TextRange {
    std::uint64_t start;
    std::uint64_t end;
};

} // namespace

LinkPassOneResult runLinkPassOne(const std::vector<LinkModule>& modules) {
    LinkPassOneResult result;
    if (modules.empty()) {
        addDiagnostic(result, LoaderSourceLocation{"<linker>", 0},
                      "no input modules provided");
        return result;
    }

    LinkPlan plan;
    std::unordered_set<std::string> symbolNames;
    std::uint64_t nextImageOffset = 0;
    plan.modules.reserve(modules.size());

    for (std::size_t moduleIndex = 0; moduleIndex < modules.size(); ++moduleIndex) {
        const LinkModule& module = modules[moduleIndex];
        const HeaderRecord& header = module.header;
        const std::uint64_t originalOrigin = header.originalStartAddress;
        const std::uint64_t moduleLength = header.programLength;
        const std::uint64_t originalEnd = originalOrigin + moduleLength;

        if (originalOrigin > kMaximumHexValue ||
            moduleLength > kMaximumHexValue ||
            originalEnd > kAddressSpaceLimit) {
            addDiagnostic(result, header.location,
                          "H record range exceeds the SIC/XE 24-bit address space",
                          header.originalText);
            return result;
        }

        // H's length is a six-digit hexadecimal field. Its exclusive end may
        // reach 0x1000000, but the total length itself may not exceed FFFFFF.
        if (nextImageOffset > kMaximumHexValue ||
            moduleLength > kMaximumHexValue - nextImageOffset) {
            addDiagnostic(result, header.location,
                          "linked image length exceeds the six-digit H field",
                          header.originalText);
            return result;
        }

        const std::uint64_t moduleImageOffset = nextImageOffset;
        plan.modules.push_back(LinkModulePlacement{
            moduleIndex,
            header.originalStartAddress,
            static_cast<std::uint32_t>(moduleImageOffset),
            header.programLength,
            header.location});

        if (!header.programName.empty()) {
            if (!symbolNames.insert(header.programName).second) {
                addDiagnostic(result, header.location,
                              "duplicate external symbol in TSE: " + header.programName,
                              header.originalText);
            } else {
                plan.symbols.push_back(LinkSymbol{
                    header.programName,
                    static_cast<std::uint32_t>(moduleImageOffset),
                    false,
                    moduleIndex,
                    header.location});
            }
        }

        std::vector<TextRange> textRanges;
        textRanges.reserve(module.textRecords.size());
        for (const TextRecord& text : module.textRecords) {
            const std::uint64_t textStart = text.originalAddress;
            const std::uint64_t textLength = text.bytes.size();
            if (textLength == 0 || textStart < originalOrigin ||
                textStart >= originalEnd || textLength > originalEnd - textStart) {
                addDiagnostic(result, text.location,
                              "T record lies outside the range declared by H",
                              text.originalText);
                continue;
            }

            const std::uint64_t textEnd = textStart + textLength;
            for (const TextRange& previous : textRanges) {
                if (textStart < previous.end && previous.start < textEnd) {
                    addDiagnostic(result, text.location,
                                  "T record overlaps another T record",
                                  text.originalText);
                    break;
                }
            }
            textRanges.push_back(TextRange{textStart, textEnd});
        }

        for (const LinkDefinition& definition : module.definitions) {
            if (definition.name.empty()) {
                addDiagnostic(result, definition.location,
                              "D record defines an empty symbol name");
                continue;
            }

            const bool duplicateName =
                !symbolNames.insert(definition.name).second;
            if (duplicateName) {
                addDiagnostic(result, definition.location,
                              "duplicate external symbol in TSE: " + definition.name);
            }

            std::uint32_t imageValue = definition.value;
            if (definition.isAbsolute) {
                if (definition.value > kMaximumHexValue) {
                    addDiagnostic(result, definition.location,
                                  "absolute D symbol exceeds the six-digit hexadecimal field");
                    continue;
                }
            } else {
                const std::uint64_t originalValue = definition.value;
                if (originalValue < originalOrigin || originalValue >= originalEnd) {
                    addDiagnostic(result, definition.location,
                                  "relative D symbol lies outside the range declared by H");
                    continue;
                }

                const std::uint64_t resolvedValue =
                    moduleImageOffset + (originalValue - originalOrigin);
                if (resolvedValue > kMaximumHexValue) {
                    addDiagnostic(result, definition.location,
                                  "relative D symbol exceeds the six-digit hexadecimal field");
                    continue;
                }
                imageValue = static_cast<std::uint32_t>(resolvedValue);
            }

            if (duplicateName) {
                continue;
            }
            plan.symbols.push_back(LinkSymbol{
                definition.name,
                imageValue,
                definition.isAbsolute,
                moduleIndex,
                definition.location});
        }

        if (module.end.originalExecutionAddress.has_value()) {
            const std::uint64_t originalEntry =
                *module.end.originalExecutionAddress;
            if (originalEntry < originalOrigin || originalEntry >= originalEnd) {
                addDiagnostic(result, module.end.location,
                              "E record address lies outside the range declared by H",
                              module.end.originalText);
            } else if (moduleIndex == 0) {
                const std::uint64_t entryImageOffset =
                    moduleImageOffset + (originalEntry - originalOrigin);
                if (entryImageOffset > kMaximumHexValue) {
                    addDiagnostic(result, module.end.location,
                                  "entry offset exceeds the six-digit hexadecimal field",
                                  module.end.originalText);
                } else {
                    plan.entryImageOffset =
                        static_cast<std::uint32_t>(entryImageOffset);
                }
            }
        }

        nextImageOffset += moduleLength;
    }

    plan.totalLength = static_cast<std::uint32_t>(nextImageOffset);
    if (result.diagnostics.empty()) {
        result.plan = std::move(plan);
    }
    return result;
}
