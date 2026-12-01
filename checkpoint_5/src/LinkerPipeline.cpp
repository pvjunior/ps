#include "LinkerPipeline.h"

#include "ObjectParser.h"

// [PONTO DE CONEXÃO 1 - Parser de Módulos do Integrante 2 (já conectado)]
#include "LinkerObjectParser.h"

// [PONTO DE CONEXÃO 2 - Tipos e Passagens 1 e 2 (Integrantes 1, 3 e 4)]
// Detecta automaticamente LinkerPassOne.h e LinkerPassTwo.h quando forem adicionados.
// (LinkerTypes.h só é incluído junto com as passagens externas para evitar colisão
// temporária caso LinkerTypes.h chegue antes de LinkerObjectParser.h ser atualizado.)
#if __has_include("LinkerPassOne.h") && __has_include("LinkerPassTwo.h")
#if __has_include("LinkerTypes.h")
#include "LinkerTypes.h"
#endif
#include "LinkerPassOne.h"
#include "LinkerPassTwo.h"
#define HAS_EXTERNAL_LINKER_PASSES 1
#else
#define HAS_EXTERNAL_LINKER_PASSES 0
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kMaxHexAddress = 0xFFFFFFu;
constexpr std::uint64_t kAddressSpaceLimit = 0x1000000ULL;
constexpr std::size_t kMaxTextRecordBytes = 30U;

LoaderDiagnostic makeDiagnostic(const std::string& file,
                                std::uint32_t line,
                                const std::string& message,
                                const std::string& originalText = {}) {
    return LoaderDiagnostic{LoaderSourceLocation{file, line}, message, originalText};
}

std::string resolveDiagnosticFile(const LoaderSourceLocation& location,
                                  const std::string& fallbackFile) {
    if (!location.file.empty()) {
        return location.file;
    }
    if (!fallbackFile.empty()) {
        return fallbackFile;
    }
    return "<output>";
}

std::string normalizePathForComparison(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path normalized = std::filesystem::weakly_canonical(path, ec);
    if (ec) {
        ec.clear();
        normalized = std::filesystem::absolute(path, ec);
        if (ec) {
            normalized = path;
        }
        normalized = normalized.lexically_normal();
    }

    std::string text = normalized.generic_string();
#ifdef _WIN32
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
#endif
    return text;
}

bool pathsReferToSameFile(const std::string& first, const std::string& second) {
    const std::filesystem::path p1(first);
    const std::filesystem::path p2(second);

    std::error_code ec;
    if (std::filesystem::exists(p1, ec) && !ec &&
        std::filesystem::exists(p2, ec) && !ec) {
        const bool equiv = std::filesystem::equivalent(p1, p2, ec);
        if (!ec) {
            return equiv;
        }
    }

    return normalizePathForComparison(p1) == normalizePathForComparison(p2);
}

std::string formatProgramName(const std::string& rawName) {
    std::string clean;
    clean.reserve(6);
    for (char ch : rawName) {
        if (clean.size() == 6U) {
            break;
        }
        if (ch == '\r' || ch == '\n') {
            continue;
        }
        clean.push_back(ch);
    }
    while (clean.size() < 6U) {
        clean.push_back(' ');
    }
    return clean;
}

bool writeFileAtomically(const std::string& outputPath,
                         const std::string& content,
                         std::string& errorMessage) {
    if (outputPath.empty()) {
        errorMessage = "empty output file path";
        return false;
    }

    const std::filesystem::path targetPath(outputPath);
    std::error_code dirEc;
    if (std::filesystem::is_directory(targetPath, dirEc) && !dirEc) {
        errorMessage = "output path points to a directory: " + outputPath;
        return false;
    }

    std::filesystem::path tempPath(outputPath + ".tmp");
    for (int suffix = 1; suffix <= 100; ++suffix) {
        std::error_code tmpEc;
        if (!std::filesystem::exists(tempPath, tmpEc) || tmpEc) {
            break;
        }
        tempPath = std::filesystem::path(
            outputPath + ".tmp." + std::to_string(suffix));
    }

    {
        std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
        if (!stream.is_open() || !stream.good()) {
            errorMessage =
                "could not open temporary output file: " + tempPath.string();
            return false;
        }

        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
        stream.flush();
        const bool flushOk = stream.good();
        stream.close();

        if (!flushOk || stream.fail() || stream.bad()) {
            std::error_code removeEc;
            std::filesystem::remove(tempPath, removeEc);
            errorMessage = "I/O error while writing linked object file";
            return false;
        }
    }

    std::error_code renameEc;
    std::filesystem::rename(tempPath, targetPath, renameEc);
    if (renameEc) {
        // Fallback seguro para sistemas onde rename não sobrescreve destino existente:
        // move o arquivo antigo para um backup antes de publicar e restaura se o segundo rename falhar,
        // garantindo que uma saída válida anterior nunca seja apagada em caso de erro.
        std::error_code existsEc;
        if (std::filesystem::exists(targetPath, existsEc) && !existsEc) {
            std::filesystem::path backupPath(outputPath + ".bak");
            for (int suffix = 1; suffix <= 100; ++suffix) {
                std::error_code bakEc;
                if (!std::filesystem::exists(backupPath, bakEc) || bakEc) {
                    break;
                }
                backupPath = std::filesystem::path(
                    outputPath + ".bak." + std::to_string(suffix));
            }

            std::error_code backupEc;
            std::filesystem::rename(targetPath, backupPath, backupEc);
            if (!backupEc) {
                renameEc.clear();
                std::filesystem::rename(tempPath, targetPath, renameEc);
                if (renameEc) {
                    std::error_code restoreEc;
                    std::filesystem::rename(backupPath, targetPath, restoreEc);
                } else {
                    std::error_code removeBakEc;
                    std::filesystem::remove(backupPath, removeBakEc);
                }
            }
        }
    }

    if (renameEc) {
        std::error_code cleanupEc;
        std::filesystem::remove(tempPath, cleanupEc);
        errorMessage =
            "could not publish linked object file: " + renameEc.message();
        return false;
    }

    return true;
}

#if !HAS_EXTERNAL_LINKER_PASSES
// ============================================================================
// IMPLEMENTAÇÃO PROVISÓRIA DE PASSAGEM 1 E PASSAGEM 2 (APENAS FALLBACK)
// Usada somente enquanto LinkerPassOne.h e LinkerPassTwo.h (Integrantes 3 e 4)
// ainda não foram adicionados ao repositório.
// ============================================================================

struct FallbackTseEntry {
    std::uint32_t value = 0;
    bool isAbsolute = false;
    LoaderSourceLocation location;
};

struct FallbackLinkPlan {
    std::vector<std::uint32_t> moduleOffsets;
    std::uint32_t totalLength = 0;
    std::optional<std::uint32_t> executionOffset;
    std::map<std::string, FallbackTseEntry> externalSymbols;
};

struct FallbackPassOneResult {
    std::optional<FallbackLinkPlan> plan;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return plan.has_value() && diagnostics.empty();
    }
};

struct FallbackPassTwoResult {
    std::optional<ParsedObject> object;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return object.has_value() && diagnostics.empty();
    }
};

FallbackPassOneResult fallbackRunPassOne(const std::vector<LinkModule>& modules) {
    FallbackPassOneResult result;
    if (modules.empty()) {
        result.diagnostics.push_back(
            makeDiagnostic("<linker>", 0, "no input modules provided"));
        return result;
    }

    FallbackLinkPlan plan;
    plan.moduleOffsets.reserve(modules.size());
    std::uint64_t currentOffset = 0;

    for (std::size_t idx = 0; idx < modules.size(); ++idx) {
        const LinkModule& mod = modules[idx];
        const std::uint64_t modOrigin = mod.header.originalStartAddress;
        const std::uint64_t modLength = mod.header.programLength;
        const std::uint64_t modEnd = modOrigin + modLength;

        if (modOrigin > kMaxHexAddress || modLength > kMaxHexAddress ||
            modEnd > kAddressSpaceLimit) {
            result.diagnostics.push_back(makeDiagnostic(
                mod.header.location.file, mod.header.location.line,
                "H record range exceeds SIC/XE 24-bit address space",
                mod.header.originalText));
            continue;
        }

        if (currentOffset > kMaxHexAddress ||
            currentOffset + modLength > kAddressSpaceLimit) {
            result.diagnostics.push_back(makeDiagnostic(
                mod.header.location.file, mod.header.location.line,
                "linked image length exceeds SIC/XE 24-bit address space",
                mod.header.originalText));
            continue;
        }

        const std::uint32_t moduleStart = static_cast<std::uint32_t>(currentOffset);
        plan.moduleOffsets.push_back(moduleStart);

        if (!mod.header.programName.empty()) {
            const auto inserted = plan.externalSymbols.emplace(
                mod.header.programName,
                FallbackTseEntry{moduleStart, false, mod.header.location});
            if (!inserted.second) {
                result.diagnostics.push_back(makeDiagnostic(
                    mod.header.location.file, mod.header.location.line,
                    "duplicate external symbol in TSE: " + mod.header.programName,
                    mod.header.originalText));
            }
        }

        std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
        for (const TextRecord& text : mod.textRecords) {
            const std::uint64_t start = text.originalAddress;
            const std::uint64_t len = text.bytes.size();
            const std::uint64_t end = start + len;
            if (len == 0 || start < modOrigin || end > modEnd) {
                result.diagnostics.push_back(makeDiagnostic(
                    text.location.file, text.location.line,
                    "T record lies outside the range declared by H",
                    text.originalText));
                continue;
            }
            for (const auto& prev : ranges) {
                if (start < prev.second && prev.first < end) {
                    result.diagnostics.push_back(makeDiagnostic(
                        text.location.file, text.location.line,
                        "T record overlaps another T record",
                        text.originalText));
                    break;
                }
            }
            ranges.emplace_back(start, end);
        }

        for (const LinkDefinition& def : mod.definitions) {
            std::uint32_t resolvedValue = def.value;
            if (!def.isAbsolute) {
                if (def.value < modOrigin || def.value >= modEnd) {
                    result.diagnostics.push_back(makeDiagnostic(
                        def.location.file, def.location.line,
                        "relative D symbol lies outside module range: " + def.name));
                    continue;
                }
                resolvedValue = static_cast<std::uint32_t>(
                    currentOffset + (static_cast<std::uint64_t>(def.value) - modOrigin));
            }
            const auto inserted = plan.externalSymbols.emplace(
                def.name, FallbackTseEntry{resolvedValue, def.isAbsolute, def.location});
            if (!inserted.second) {
                result.diagnostics.push_back(makeDiagnostic(
                    def.location.file, def.location.line,
                    "duplicate external symbol in TSE: " + def.name));
            }
        }

        if (mod.end.originalExecutionAddress.has_value()) {
            const std::uint32_t entry = *mod.end.originalExecutionAddress;
            if (entry < modOrigin || entry >= modEnd) {
                result.diagnostics.push_back(makeDiagnostic(
                    mod.end.location.file, mod.end.location.line,
                    "E record address lies outside module range",
                    mod.end.originalText));
            } else if (idx == 0U) {
                plan.executionOffset = static_cast<std::uint32_t>(
                    currentOffset + (static_cast<std::uint64_t>(entry) - modOrigin));
            }
        }

        currentOffset += modLength;
    }

    if (currentOffset > kMaxHexAddress) {
        result.diagnostics.push_back(makeDiagnostic(
            modules.back().header.location.file, modules.back().header.location.line,
            "total linked program length exceeds 6-digit hexadecimal H field"));
    }

    if (result.diagnostics.empty()) {
        plan.totalLength = static_cast<std::uint32_t>(currentOffset);
        result.plan = std::move(plan);
    }
    return result;
}

FallbackPassTwoResult fallbackRunPassTwo(const std::vector<LinkModule>& modules,
                                         const FallbackLinkPlan& plan,
                                         std::optional<std::uint32_t> loadAddress) {
    FallbackPassTwoResult result;
    const std::uint32_t base = loadAddress.value_or(0U);

    if (loadAddress.has_value()) {
        if (base > kMaxHexAddress ||
            static_cast<std::uint64_t>(base) + plan.totalLength > kAddressSpaceLimit) {
            result.diagnostics.push_back(makeDiagnostic(
                modules.front().header.location.file,
                modules.front().header.location.line,
                "linked image with load address exceeds SIC/XE 24-bit address space"));
            return result;
        }
    }

    ParsedObject out;
    HeaderRecord header;
    header.programName = modules.front().header.programName;
    header.originalStartAddress = base;
    header.programLength = plan.totalLength;
    out.header = header;

    struct FieldAccumulator {
        std::int64_t deltaSum = 0;
        std::int64_t baseCoeff = 0;
        LoaderSourceLocation location;
        std::string originalText;
    };

    for (std::size_t modIdx = 0; modIdx < modules.size(); ++modIdx) {
        const LinkModule& mod = modules[modIdx];
        const std::uint32_t modStart = plan.moduleOffsets[modIdx];
        const std::int64_t localDelta =
            static_cast<std::int64_t>(modStart) -
            static_cast<std::int64_t>(mod.header.originalStartAddress);

        std::set<std::string> declaredRefs;
        for (const LinkReference& ref : mod.references) {
            declaredRefs.insert(ref.name);
        }

        std::map<std::uint32_t, std::pair<std::size_t, std::size_t>> modByteMap;

        for (const TextRecord& text : mod.textRecords) {
            TextRecord shifted = text;
            const std::uint32_t imgOffset = static_cast<std::uint32_t>(
                static_cast<std::int64_t>(text.originalAddress) + localDelta);
            shifted.originalAddress = base + imgOffset;
            const std::size_t blockIdx = out.textRecords.size();
            for (std::size_t i = 0; i < shifted.bytes.size(); ++i) {
                modByteMap[imgOffset + static_cast<std::uint32_t>(i)] = {blockIdx, i};
            }
            out.textRecords.push_back(std::move(shifted));
        }

        // Acumula modificações por par (deslocamento na imagem, largura em meios-bytes).
        std::map<std::pair<std::uint32_t, std::uint8_t>, FieldAccumulator> accumulators;
        for (const LinkModification& modEntry : mod.modificationRecords) {
            const std::uint8_t width = modEntry.record.fieldLengthHalfBytes;
            if (width < 1U || width > 6U) {
                result.diagnostics.push_back(makeDiagnostic(
                    modEntry.record.location.file, modEntry.record.location.line,
                    "M record field length must be between 1 and 6 half-bytes",
                    modEntry.record.originalText));
                continue;
            }

            const std::int64_t fieldImgOffsetSigned =
                static_cast<std::int64_t>(modEntry.record.originalAddress) + localDelta;
            if (fieldImgOffsetSigned < 0 || fieldImgOffsetSigned > kMaxHexAddress) {
                result.diagnostics.push_back(makeDiagnostic(
                    modEntry.record.location.file, modEntry.record.location.line,
                    "M record address lies outside module range",
                    modEntry.record.originalText));
                continue;
            }

            const std::uint32_t fieldImgOffset =
                static_cast<std::uint32_t>(fieldImgOffsetSigned);
            const std::size_t byteCount = (static_cast<std::size_t>(width) + 1U) / 2U;
            bool missing = false;
            for (std::size_t i = 0; i < byteCount; ++i) {
                if (modByteMap.find(fieldImgOffset + static_cast<std::uint32_t>(i)) ==
                    modByteMap.end()) {
                    missing = true;
                    break;
                }
            }
            if (missing) {
                result.diagnostics.push_back(makeDiagnostic(
                    modEntry.record.location.file, modEntry.record.location.line,
                    "M record references bytes in a gap outside module T records",
                    modEntry.record.originalText));
                continue;
            }

            std::int64_t termDelta = 0;
            std::int64_t termBaseCoeff = 0;
            if (!modEntry.term.has_value()) {
                termDelta = localDelta;
                termBaseCoeff = 1;
            } else {
                const std::string& sym = modEntry.term->symbol;
                if (declaredRefs.find(sym) == declaredRefs.end()) {
                    result.diagnostics.push_back(makeDiagnostic(
                        modEntry.record.location.file, modEntry.record.location.line,
                        "external symbol not declared in R record: " + sym,
                        modEntry.record.originalText));
                    continue;
                }
                const auto tseIt = plan.externalSymbols.find(sym);
                if (tseIt == plan.externalSymbols.end()) {
                    result.diagnostics.push_back(makeDiagnostic(
                        modEntry.record.location.file, modEntry.record.location.line,
                        "undefined external symbol: " + sym,
                        modEntry.record.originalText));
                    continue;
                }
                const std::int64_t sign =
                    (modEntry.term->sign == LinkModificationSign::Add) ? 1 : -1;
                termDelta = sign * static_cast<std::int64_t>(tseIt->second.value);
                if (!tseIt->second.isAbsolute) {
                    termBaseCoeff = sign;
                }
            }

            auto& acc = accumulators[{fieldImgOffset, width}];
            acc.location = modEntry.record.location;
            acc.originalText = modEntry.record.originalText;
            acc.deltaSum += termDelta;
            acc.baseCoeff += termBaseCoeff;
        }

        // Verifica sobreposição parcial entre campos modificados do mesmo módulo.
        std::map<std::uint32_t, std::pair<std::uint32_t, std::uint8_t>> claimedBytes;
        for (const auto& [key, acc] : accumulators) {
            const std::uint32_t fieldOffset = key.first;
            const std::uint8_t width = key.second;
            const std::size_t byteCount = (static_cast<std::size_t>(width) + 1U) / 2U;

            bool overlaps = false;
            for (std::size_t i = 0; i < byteCount; ++i) {
                const auto it = claimedBytes.find(fieldOffset + static_cast<std::uint32_t>(i));
                if (it != claimedBytes.end() && it->second != key) {
                    overlaps = true;
                    break;
                }
                claimedBytes[fieldOffset + static_cast<std::uint32_t>(i)] = key;
            }
            if (overlaps) {
                result.diagnostics.push_back(makeDiagnostic(
                    acc.location.file, acc.location.line,
                    "M record fields partially overlap",
                    acc.originalText));
                continue;
            }

            if (acc.baseCoeff != 0 && acc.baseCoeff != 1) {
                result.diagnostics.push_back(makeDiagnostic(
                    acc.location.file, acc.location.line,
                    "invalid relocation base coefficient (must be 0 or 1)",
                    acc.originalText));
                continue;
            }

            std::vector<std::uint8_t*> ptrs;
            ptrs.reserve(byteCount);
            for (std::size_t i = 0; i < byteCount; ++i) {
                const auto loc = modByteMap.at(fieldOffset + static_cast<std::uint32_t>(i));
                ptrs.push_back(&out.textRecords[loc.first].bytes[loc.second]);
            }

            const bool oddWidth = (width % 2U) != 0U;
            const std::uint8_t highNibble =
                oddWidth ? static_cast<std::uint8_t>((*ptrs[0]) & 0xF0U) : 0U;

            std::uint64_t origVal = 0;
            for (std::size_t i = 0; i < byteCount; ++i) {
                std::uint8_t b = *ptrs[i];
                if (i == 0 && oddWidth) {
                    b = static_cast<std::uint8_t>(b & 0x0FU);
                }
                origVal = (origVal << 8U) | b;
            }

            std::int64_t finalVal = static_cast<std::int64_t>(origVal) + acc.deltaSum;
            if (loadAddress.has_value()) {
                finalVal += static_cast<std::int64_t>(base) * acc.baseCoeff;
            }

            const std::uint64_t maxVal =
                (1ULL << (static_cast<unsigned>(width) * 4U)) - 1ULL;
            if (finalVal < 0 || static_cast<std::uint64_t>(finalVal) > maxVal) {
                result.diagnostics.push_back(makeDiagnostic(
                    acc.location.file, acc.location.line,
                    "relocated field value does not fit in M record width",
                    acc.originalText));
                continue;
            }

            std::uint64_t rem = static_cast<std::uint64_t>(finalVal);
            for (std::size_t idx = byteCount; idx > 0; --idx) {
                const std::size_t i = idx - 1U;
                const std::uint8_t lowByte = static_cast<std::uint8_t>(rem & 0xFFU);
                rem >>= 8U;
                if (i == 0 && oddWidth) {
                    *ptrs[0] = static_cast<std::uint8_t>(highNibble | (lowByte & 0x0FU));
                } else {
                    *ptrs[i] = lowByte;
                }
            }

            if (!loadAddress.has_value() && acc.baseCoeff == 1) {
                ModificationRecord outMod;
                outMod.originalAddress = fieldOffset;
                outMod.fieldLengthHalfBytes = width;
                outMod.location = acc.location;
                out.modificationRecords.push_back(outMod);
            }
        }
    }

    EndRecord endRecord;
    if (plan.executionOffset.has_value()) {
        endRecord.originalExecutionAddress = base + *plan.executionOffset;
    }
    out.end = endRecord;

    if (result.diagnostics.empty()) {
        result.object = std::move(out);
    }
    return result;
}
#endif // !HAS_EXTERNAL_LINKER_PASSES

// ============================================================================
// FUNÇÕES PONTE ISOLADAS (PARSER, PASSAGEM 1 E PASSAGEM 2)
// ============================================================================

// [PONTO DE CONEXÃO 4 - Leitura de cada módulo (Integrante 2 - já conectado)]
LinkModuleParseResult invokeParseModuleStage(const std::string& inputPath) {
    return parseLinkModuleFile(inputPath);
}

#if HAS_EXTERNAL_LINKER_PASSES
// [PONTO DE CONEXÃO 5 - Passagem 1 e Passagem 2 (Integrantes 3 e 4)]
LinkPassOneResult invokePassOneStage(const std::vector<LinkModule>& modules) {
    return runLinkPassOne(modules);
}

LinkPassTwoResult invokePassTwoStage(const std::vector<LinkModule>& modules,
                                     const LinkPlan& plan,
                                     std::optional<std::uint32_t> loadAddress) {
    return runLinkPassTwo(modules, plan, loadAddress);
}
#else
FallbackPassOneResult invokePassOneStage(const std::vector<LinkModule>& modules) {
    return fallbackRunPassOne(modules);
}

FallbackPassTwoResult invokePassTwoStage(const std::vector<LinkModule>& modules,
                                         const FallbackLinkPlan& plan,
                                         std::optional<std::uint32_t> loadAddress) {
    return fallbackRunPassTwo(modules, plan, loadAddress);
}
#endif

} // namespace

// ============================================================================
// SERIALIZAÇÃO H/T/M/E, VALIDAÇÃO E PUBLICAÇÃO ATÔMICA (INTEGRANTE 5)
// ============================================================================

ObjectSerializeResult serializeLinkedObject(const ParsedObject& object,
                                            const std::string& sourceName) {
    ObjectSerializeResult result;
    const std::string diagFile =
        !sourceName.empty() ? sourceName : std::string("<output>");

    if (!object.header.has_value()) {
        result.diagnostics.push_back(
            makeDiagnostic(diagFile, 0, "linked object is missing H record"));
    }
    if (!object.end.has_value()) {
        result.diagnostics.push_back(
            makeDiagnostic(diagFile, 0, "linked object is missing E record"));
    }
    if (!result.diagnostics.empty()) {
        return result;
    }

    const HeaderRecord& header = *object.header;
    const EndRecord& end = *object.end;

    const std::uint64_t origin64 = header.originalStartAddress;
    const std::uint64_t length64 = header.programLength;
    const std::uint64_t end64 = origin64 + length64;

    if (origin64 > kMaxHexAddress || length64 > kMaxHexAddress ||
        end64 > kAddressSpaceLimit) {
        result.diagnostics.push_back(makeDiagnostic(
            resolveDiagnosticFile(header.location, diagFile),
            header.location.line,
            "H record address or length exceeds SIC/XE 24-bit range"));
        return result;
    }

    std::ostringstream out;
    out << std::uppercase << std::hex;

    // 1. Registro H: 'H' + nome (6 chars) + origem (6 hex) + comprimento total (6 hex)
    out << 'H' << formatProgramName(header.programName)
        << std::setw(6) << std::setfill('0') << header.originalStartAddress
        << std::setw(6) << std::setfill('0') << header.programLength << '\n';

    // 2. Registros T: blocos de no máximo 30 bytes (0x1E), sem preencher lacunas nem sobrepor
    std::vector<std::pair<std::uint64_t, std::uint64_t>> serializedTextRanges;
    serializedTextRanges.reserve(object.textRecords.size());

    for (const TextRecord& block : object.textRecords) {
        if (block.bytes.empty()) {
            continue;
        }
        const std::uint64_t blockStart = block.originalAddress;
        const std::uint64_t blockSize = block.bytes.size();
        const std::uint64_t blockEnd = blockStart + blockSize;
        if (blockStart > kMaxHexAddress || blockEnd > kAddressSpaceLimit ||
            blockStart < origin64 || blockEnd > end64) {
            result.diagnostics.push_back(makeDiagnostic(
                resolveDiagnosticFile(block.location, diagFile),
                block.location.line,
                "T record lies outside the range declared by output H record"));
            return result;
        }
        for (const auto& prev : serializedTextRanges) {
            if (blockStart < prev.second && prev.first < blockEnd) {
                result.diagnostics.push_back(makeDiagnostic(
                    resolveDiagnosticFile(block.location, diagFile),
                    block.location.line,
                    "output T records overlap"));
                return result;
            }
        }
        serializedTextRanges.emplace_back(blockStart, blockEnd);

        std::size_t offset = 0;
        while (offset < block.bytes.size()) {
            const std::size_t chunk =
                std::min(kMaxTextRecordBytes, block.bytes.size() - offset);
            const std::uint32_t chunkAddress =
                block.originalAddress + static_cast<std::uint32_t>(offset);

            out << 'T'
                << std::setw(6) << std::setfill('0') << chunkAddress
                << std::setw(2) << std::setfill('0') << chunk;
            for (std::size_t i = 0; i < chunk; ++i) {
                out << std::setw(2) << std::setfill('0')
                    << static_cast<unsigned int>(block.bytes[offset + i]);
            }
            out << '\n';
            offset += chunk;
        }
    }

    // 3. Registros M locais entregues pela segunda passagem
    for (const ModificationRecord& mod : object.modificationRecords) {
        if (mod.originalAddress > kMaxHexAddress ||
            mod.fieldLengthHalfBytes == 0U ||
            mod.fieldLengthHalfBytes > 6U) {
            result.diagnostics.push_back(makeDiagnostic(
                resolveDiagnosticFile(mod.location, diagFile),
                mod.location.line,
                "invalid output M record address or field width"));
            return result;
        }
        const std::uint64_t fieldBytes =
            (static_cast<std::uint64_t>(mod.fieldLengthHalfBytes) + 1ULL) / 2ULL;
        if (static_cast<std::uint64_t>(mod.originalAddress) < origin64 ||
            static_cast<std::uint64_t>(mod.originalAddress) + fieldBytes > end64) {
            result.diagnostics.push_back(makeDiagnostic(
                resolveDiagnosticFile(mod.location, diagFile),
                mod.location.line,
                "output M record lies outside the range declared by output H record"));
            return result;
        }

        out << 'M'
            << std::setw(6) << std::setfill('0') << mod.originalAddress
            << std::setw(2) << std::setfill('0')
            << static_cast<unsigned int>(mod.fieldLengthHalfBytes) << '\n';
    }

    // 4. Registro E: preserva presença (E + 6 hex) ou ausência (apenas E) da entrada
    if (end.originalExecutionAddress.has_value()) {
        const std::uint32_t entry = *end.originalExecutionAddress;
        if (entry > kMaxHexAddress || entry < origin64 || entry >= end64) {
            result.diagnostics.push_back(makeDiagnostic(
                resolveDiagnosticFile(end.location, diagFile),
                end.location.line,
                "output E record entry address lies outside H record range"));
            return result;
        }
        out << 'E' << std::setw(6) << std::setfill('0') << entry << '\n';
    } else {
        out << "E\n";
    }

    const std::string serialized = out.str();

    // 5. Validação de compatibilidade com o leitor público do Checkpoint 4 (ObjectParser).
    const ObjectParseResult verified = parseObjectText(serialized, diagFile);
    if (!verified.success()) {
        result.diagnostics = verified.diagnostics;
        return result;
    }

    result.text = serialized;
    return result;
}

LinkResult writeLinkedObject(const ParsedObject& object,
                             const std::string& output,
                             std::size_t moduleCount) {
    LinkResult result;

    if (output.empty()) {
        result.diagnostics.push_back(
            makeDiagnostic("<output>", 0, "output path must not be empty"));
        return result;
    }

    const ObjectSerializeResult serialized = serializeLinkedObject(object, output);
    if (!serialized.success()) {
        result.diagnostics = serialized.diagnostics;
        return result;
    }

    std::string ioError;
    if (!writeFileAtomically(output, *serialized.text, ioError)) {
        result.diagnostics.push_back(makeDiagnostic(output, 0, ioError));
        return result;
    }

    result.outputPath = output;
    result.moduleCount = moduleCount;
    result.origin = object.header->originalStartAddress;
    result.length = object.header->programLength;
    result.executionAddress = object.end->originalExecutionAddress;
    result.linked = true;
    return result;
}

// ============================================================================
// ORQUESTRAÇÃO PÚBLICA DO PIPELINE DO LIGADOR
// ============================================================================

LinkResult runLinker(const std::vector<std::string>& inputs,
                     const std::string& output,
                     std::optional<std::uint32_t> loadAddress) {
    LinkResult result;

    // 1. Validações iniciais e proteção contra sobrescrita de arquivos de entrada.
    if (inputs.empty()) {
        result.diagnostics.push_back(
            makeDiagnostic("<linker>", 0, "at least one input object file is required"));
        return result;
    }
    if (output.empty()) {
        result.diagnostics.push_back(
            makeDiagnostic("<linker>", 0, "output object file path is required"));
        return result;
    }
    if (loadAddress.has_value() && *loadAddress > kMaxHexAddress) {
        result.diagnostics.push_back(makeDiagnostic(
            "<linker>", 0, "load address exceeds SIC/XE 24-bit limit (FFFFFF)"));
        return result;
    }

    for (const std::string& inputPath : inputs) {
        if (inputPath.empty()) {
            result.diagnostics.push_back(
                makeDiagnostic("<linker>", 0, "input object file path is empty"));
            return result;
        }
        if (pathsReferToSameFile(inputPath, output)) {
            result.diagnostics.push_back(makeDiagnostic(
                output, 0,
                "output path cannot overwrite input file: " + inputPath));
            return result;
        }
    }

    // 2. Leitura de todos os módulos de entrada na ordem fornecida.
    //    Só avança para a primeira passagem se TODAS as leituras tiverem sucesso.
    std::vector<LinkModule> modules;
    modules.reserve(inputs.size());
    for (const std::string& inputPath : inputs) {
        const LinkModuleParseResult parsed = invokeParseModuleStage(inputPath);
        if (!parsed.success()) {
            if (parsed.diagnostics.empty()) {
                result.diagnostics.push_back(makeDiagnostic(
                    inputPath, 0, "failed to parse input object module"));
            } else {
                result.diagnostics.insert(
                    result.diagnostics.end(),
                    parsed.diagnostics.begin(),
                    parsed.diagnostics.end());
            }
        } else {
            modules.push_back(*parsed.module);
        }
    }
    if (!result.diagnostics.empty() || modules.size() != inputs.size()) {
        return result;
    }

    // 3. Primeira passagem: posicionamento dos módulos e construção da TSE completa.
    //    Só avança para a segunda passagem após receber um plano válido.
    const auto passOneResult = invokePassOneStage(modules);
    if (!passOneResult.success()) {
        if (passOneResult.diagnostics.empty()) {
            result.diagnostics.push_back(makeDiagnostic(
                "<linker>", 0, "linker pass one failed without diagnostics"));
        } else {
            result.diagnostics = passOneResult.diagnostics;
        }
        return result;
    }

    // 4. Segunda passagem: resolução de referências externas e ajustes de M.
    //    Encaminha `loadAddress` exatamente como recebido.
    const auto passTwoResult =
        invokePassTwoStage(modules, *passOneResult.plan, loadAddress);
    if (!passTwoResult.success()) {
        if (passTwoResult.diagnostics.empty()) {
            result.diagnostics.push_back(makeDiagnostic(
                "<linker>", 0, "linker pass two failed without diagnostics"));
        } else {
            result.diagnostics = passTwoResult.diagnostics;
        }
        return result;
    }

    // 5. Valida o contrato da saída entregue pela segunda passagem:
    //    - Presença de H e E;
    //    - Modo ligador-relocador (base presente): origem em H == *loadAddress e sem registros M;
    //    - Modo ligador (base ausente): origem em H == 000000;
    //    - Nome em H correspondente ao primeiro módulo.
    ParsedObject finalObject = *passTwoResult.object;
    if (!finalObject.header.has_value()) {
        result.diagnostics.push_back(makeDiagnostic(
            output, 0, "pass two output is missing H record"));
        return result;
    }
    if (!finalObject.end.has_value()) {
        result.diagnostics.push_back(makeDiagnostic(
            output, 0, "pass two output is missing E record"));
        return result;
    }

    if (loadAddress.has_value()) {
        if (finalObject.header->originalStartAddress != *loadAddress) {
            result.diagnostics.push_back(makeDiagnostic(
                output, 0,
                "pass two output H origin does not match requested load address"));
            return result;
        }
        if (!finalObject.modificationRecords.empty()) {
            result.diagnostics.push_back(makeDiagnostic(
                output, 0,
                "ligador-relocador output must not contain pending M records"));
            return result;
        }
    } else {
        if (finalObject.header->originalStartAddress != 0U) {
            result.diagnostics.push_back(makeDiagnostic(
                output, 0,
                "ligador mode output H origin must be 000000"));
            return result;
        }
    }

    // Garante que o registro H de saída use o nome do primeiro módulo (README Parte 5).
    finalObject.header->programName = modules.front().header.programName;

    // 6. Validação, serialização H/T/M/E e gravação atômica em `output`.
    return writeLinkedObject(finalObject, output, modules.size());
}
