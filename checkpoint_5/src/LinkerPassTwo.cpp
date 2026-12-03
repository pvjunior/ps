#include "LinkerPassTwo.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace {

constexpr std::int64_t kAddressSpaceLimit = 0x1000000;  // 2^24
constexpr std::int64_t kMaxHexAddress = 0xFFFFFF;
constexpr unsigned kMinFieldWidth = 1;
constexpr unsigned kMaxFieldWidth = 6;

LoaderDiagnostic makeDiagnostic(const LoaderSourceLocation& where,
                                const std::string& message,
                                const std::string& originalText = {}) {
    return LoaderDiagnostic{where, message, originalText};
}

// Segmento de texto de um módulo, já mapeado para a imagem.
struct Segment {
    std::int64_t imageStart = 0;
    std::int64_t imageEnd = 0;  // exclusivo
    std::size_t textIndex = 0;  // índice em out.textRecords
};

// Referência a um byte já gravado em out.textRecords.
struct ByteRef {
    std::size_t textIndex = 0;
    std::size_t byteIndex = 0;
};

// Um campo (endereço na imagem + largura) e tudo o que foi acumulado nele.
struct Field {
    std::int64_t imageAddress = 0;
    std::uint8_t width = 0;
    std::int64_t delta = 0;        // soma com sinal dos termos
    std::int64_t baseCoeff = 0;    // coeficiente de base acumulado
    std::vector<ByteRef> bytes;
    LoaderSourceLocation location; // primeiro M que tocou o campo
    std::string originalText;
};

struct FieldKey {
    std::int64_t address;
    std::uint8_t width;
    bool operator==(const FieldKey& other) const noexcept {
        return address == other.address && width == other.width;
    }
};

struct FieldKeyHash {
    std::size_t operator()(const FieldKey& key) const noexcept {
        return std::hash<std::int64_t>()(key.address) * 31U + key.width;
    }
};

// Intervalo de nibbles ocupado por um campo. Larguras ímpares começam no
// nibble baixo do primeiro byte; larguras pares, no nibble alto.
std::pair<std::int64_t, std::int64_t> nibbleRange(const Field& field) {
    const std::int64_t first = 2 * field.imageAddress + (field.width % 2);
    return {first, first + field.width};  // [first, last)
}

class ModuleLinker {
public:
    ModuleLinker(const LinkModule& module,
                 const LinkModulePlacement& placement,
                 const std::unordered_map<std::string, const LinkSymbol*>& tse,
                 std::optional<std::uint32_t> loadAddress,
                 ParsedObject& out,
                 std::vector<LoaderDiagnostic>& diagnostics)
        : module_(module),
          placement_(placement),
          tse_(tse),
          loadAddress_(loadAddress),
          out_(out),
          diagnostics_(diagnostics) {}

    void run() {
        if (!mapTextRecords()) {
            return;
        }
        collectFields();
        applyFields();
    }

private:
    const LinkModule& module_;
    const LinkModulePlacement& placement_;
    const std::unordered_map<std::string, const LinkSymbol*>& tse_;
    std::optional<std::uint32_t> loadAddress_;
    ParsedObject& out_;
    std::vector<LoaderDiagnostic>& diagnostics_;

    std::vector<Segment> segments_;  // ordenados por imageStart
    std::vector<Field> fields_;      // em ordem de primeira aparição
    std::unordered_map<FieldKey, std::size_t, FieldKeyHash> fieldIndex_;

    std::int64_t base() const { return loadAddress_.value_or(0U); }

    // Deslocamento do endereço original `address` na imagem.
    std::int64_t toImage(std::uint32_t address) const {
        return static_cast<std::int64_t>(placement_.imageOffset) +
               (static_cast<std::int64_t>(address) -
                static_cast<std::int64_t>(placement_.originalOrigin));
    }

    // Etapa 1: copia os blocos T deslocados para a imagem, preservando lacunas.
    bool mapTextRecords() {
        const std::int64_t moduleStart = placement_.imageOffset;
        const std::int64_t moduleEnd = moduleStart + placement_.programLength;
        bool ok = true;

        for (const TextRecord& text : module_.textRecords) {
            if (text.bytes.empty()) {
                continue;
            }
            const std::int64_t start = toImage(text.originalAddress);
            const std::int64_t end = start + static_cast<std::int64_t>(text.bytes.size());
            if (start < moduleStart || end > moduleEnd) {
                diagnostics_.push_back(makeDiagnostic(
                    text.location, "T record lies outside the module range declared by H",
                    text.originalText));
                ok = false;
                continue;
            }

            TextRecord shifted = text;
            shifted.originalAddress = static_cast<std::uint32_t>(base() + start);
            segments_.push_back({start, end, out_.textRecords.size()});
            out_.textRecords.push_back(std::move(shifted));
        }

        std::sort(segments_.begin(), segments_.end(),
                  [](const Segment& a, const Segment& b) { return a.imageStart < b.imageStart; });
        for (std::size_t i = 1; i < segments_.size(); ++i) {
            if (segments_[i].imageStart < segments_[i - 1].imageEnd) {
                const TextRecord& text = out_.textRecords[segments_[i].textIndex];
                diagnostics_.push_back(makeDiagnostic(
                    text.location, "T record overlaps another T record of the same module",
                    text.originalText));
                ok = false;
            }
        }
        return ok;
    }

    // Localiza o byte da imagem `address`, se pertencer a algum bloco T do módulo.
    std::optional<ByteRef> findByte(std::int64_t address) const {
        auto it = std::upper_bound(
            segments_.begin(), segments_.end(), address,
            [](std::int64_t value, const Segment& s) { return value < s.imageStart; });
        if (it == segments_.begin()) {
            return std::nullopt;
        }
        --it;
        if (address >= it->imageEnd) {
            return std::nullopt;
        }
        return ByteRef{it->textIndex, static_cast<std::size_t>(address - it->imageStart)};
    }

    // Etapa 2: valida cada M e acumula suas parcelas por (endereço, largura).
    void collectFields() {
        std::unordered_set<std::string> declared;
        for (const LinkReference& ref : module_.references) {
            declared.insert(ref.name);
        }

        for (const LinkModification& mod : module_.modificationRecords) {
            const ModificationRecord& record = mod.record;
            const unsigned width = record.fieldLengthHalfBytes;

            if (width < kMinFieldWidth || width > kMaxFieldWidth) {
                diagnostics_.push_back(makeDiagnostic(
                    record.location, "M record field length must be between 1 and 6 half-bytes",
                    record.originalText));
                continue;
            }

            const std::int64_t address = toImage(record.originalAddress);
            const std::int64_t byteCount = (static_cast<std::int64_t>(width) + 1) / 2;
            std::vector<ByteRef> bytes;
            bool present = true;
            for (std::int64_t i = 0; i < byteCount && present; ++i) {
                const auto ref = findByte(address + i);
                if (!ref) {
                    present = false;
                } else {
                    bytes.push_back(*ref);
                }
            }
            if (!present) {
                diagnostics_.push_back(makeDiagnostic(
                    record.location,
                    "M record field is not fully covered by T records of its module "
                    "(gap or outside module)",
                    record.originalText));
                continue;
            }

            std::int64_t delta = 0;
            std::int64_t coeff = 0;
            if (!mod.term) {
                delta = static_cast<std::int64_t>(placement_.imageOffset) -
                        static_cast<std::int64_t>(placement_.originalOrigin);
                coeff = 1;
            } else {
                const std::string& name = mod.term->symbol;
                if (declared.find(name) == declared.end()) {
                    diagnostics_.push_back(makeDiagnostic(
                        record.location,
                        "external symbol not declared in R record: " + name,
                        record.originalText));
                    continue;
                }
                const auto symbol = tse_.find(name);
                if (symbol == tse_.end()) {
                    diagnostics_.push_back(makeDiagnostic(
                        record.location, "undefined external symbol: " + name,
                        record.originalText));
                    continue;
                }
                const std::int64_t sign =
                    mod.term->sign == LinkModificationSign::Add ? 1 : -1;
                delta = sign * static_cast<std::int64_t>(symbol->second->value);
                if (!symbol->second->isAbsolute) {
                    coeff = sign;
                }
            }

            const FieldKey key{address, static_cast<std::uint8_t>(width)};
            auto found = fieldIndex_.find(key);
            if (found == fieldIndex_.end()) {
                Field field;
                field.imageAddress = address;
                field.width = static_cast<std::uint8_t>(width);
                field.bytes = std::move(bytes);
                field.location = record.location;
                field.originalText = record.originalText;
                fieldIndex_.emplace(key, fields_.size());
                fields_.push_back(std::move(field));
                found = fieldIndex_.find(key);
            }
            Field& field = fields_[found->second];
            field.delta += delta;
            field.baseCoeff += coeff;
        }
    }

    // Etapa 3: rejeita sobreposição parcial e grava os valores.
    void applyFields() {
        // Sobreposição parcial: mesmo módulo, pares (endereço, largura) distintos
        // cujos nibbles se cruzam.
        std::vector<std::size_t> order(fields_.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return nibbleRange(fields_[a]).first < nibbleRange(fields_[b]).first;
        });
        std::vector<bool> overlapping(fields_.size(), false);
        for (std::size_t i = 1; i < order.size(); ++i) {
            const Field& previous = fields_[order[i - 1]];
            const Field& current = fields_[order[i]];
            if (nibbleRange(current).first < nibbleRange(previous).second) {
                overlapping[order[i]] = true;
                overlapping[order[i - 1]] = true;
                diagnostics_.push_back(makeDiagnostic(
                    current.location, "M record fields partially overlap",
                    current.originalText));
            }
        }

        for (std::size_t i = 0; i < fields_.size(); ++i) {
            if (overlapping[i]) {
                continue;
            }
            applyField(fields_[i]);
        }
    }

    void applyField(const Field& field) {
        if (field.baseCoeff != 0 && field.baseCoeff != 1) {
            diagnostics_.push_back(makeDiagnostic(
                field.location,
                "invalid relocation base coefficient (must be 0 or 1)",
                field.originalText));
            return;
        }

        const bool odd = (field.width % 2) != 0;
        auto byteAt = [&](std::size_t i) -> std::uint8_t& {
            return out_.textRecords[field.bytes[i].textIndex].bytes[field.bytes[i].byteIndex];
        };

        // Valor original sem sinal (nibble alto do 1º byte fica de fora se ímpar).
        std::int64_t original = 0;
        for (std::size_t i = 0; i < field.bytes.size(); ++i) {
            std::uint8_t value = byteAt(i);
            if (i == 0 && odd) {
                value = static_cast<std::uint8_t>(value & 0x0FU);
            }
            original = (original << 8) | value;
        }

        // Modo ligador: valor acumulado. Ligador-relocador: acumulado + B * coeficiente.
        std::int64_t value = original + field.delta;
        if (loadAddress_) {
            value += base() * field.baseCoeff;
        }

        const std::int64_t maxValue = (std::int64_t{1} << (4 * field.width)) - 1;
        if (value < 0 || value > maxValue) {
            diagnostics_.push_back(makeDiagnostic(
                field.location, "resulting field value does not fit in the M record width",
                field.originalText));
            return;
        }

        // Grava preservando o nibble alto do primeiro byte (flags do formato 4)
        // e todos os bits fora do campo.
        std::int64_t remaining = value;
        for (std::size_t index = field.bytes.size(); index-- > 0;) {
            const auto low = static_cast<std::uint8_t>(remaining & 0xFF);
            remaining >>= 8;
            if (index == 0 && odd) {
                byteAt(0) = static_cast<std::uint8_t>((byteAt(0) & 0xF0U) | (low & 0x0FU));
            } else {
                byteAt(index) = low;
            }
        }

        // No modo ligador, cada campo relocável vira um M local na imagem.
        if (!loadAddress_ && field.baseCoeff == 1) {
            ModificationRecord residual;
            residual.originalAddress = static_cast<std::uint32_t>(field.imageAddress);
            residual.fieldLengthHalfBytes = field.width;
            residual.location = field.location;
            out_.modificationRecords.push_back(std::move(residual));
        }
    }
};

}  // namespace

LinkPassTwoResult runLinkPassTwo(const std::vector<LinkModule>& modules,
                                const LinkPlan& plan,
                                std::optional<std::uint32_t> loadAddress) {
    LinkPassTwoResult result;
    auto& diagnostics = result.diagnostics;
    const LoaderSourceLocation linkerLocation{"<linker>", 0};

    if (modules.empty()) {
        diagnostics.push_back(makeDiagnostic(linkerLocation, "no input modules provided"));
        return result;
    }
    if (plan.modules.size() != modules.size()) {
        diagnostics.push_back(makeDiagnostic(
            modules.front().header.location,
            "link plan does not match the number of modules"));
        return result;
    }

    const std::int64_t base = loadAddress.value_or(0U);
    if (loadAddress) {
        // Faixa toda da imagem após aplicar a base.
        if (base > kMaxHexAddress ||
            base + static_cast<std::int64_t>(plan.totalLength) > kAddressSpaceLimit) {
            diagnostics.push_back(makeDiagnostic(
                modules.front().header.location,
                "linked image with load address exceeds SIC/XE 24-bit address space",
                modules.front().header.originalText));
            return result;
        }
    }

    // TSE por nome (a primeira definição prevalece; duplicatas são da passagem 1).
    std::unordered_map<std::string, const LinkSymbol*> tse;
    for (const LinkSymbol& symbol : plan.symbols) {
        tse.emplace(symbol.name, &symbol);
    }

    ParsedObject out;
    HeaderRecord header;
    header.programName = modules.front().header.programName;
    header.originalStartAddress = static_cast<std::uint32_t>(base);
    header.programLength = plan.totalLength;
    header.location = modules.front().header.location;
    out.header = std::move(header);
    out.location = modules.front().location;

    for (std::size_t i = 0; i < modules.size(); ++i) {
        if (plan.modules[i].moduleIndex != i) {
            diagnostics.push_back(makeDiagnostic(
                modules[i].header.location,
                "link plan placement is out of order for this module"));
            continue;
        }
        const std::int64_t moduleEnd = static_cast<std::int64_t>(plan.modules[i].imageOffset) +
                                       plan.modules[i].programLength;
        if (moduleEnd > static_cast<std::int64_t>(plan.totalLength)) {
            diagnostics.push_back(makeDiagnostic(
                modules[i].header.location,
                "module placement exceeds the total length of the linked image",
                modules[i].header.originalText));
            continue;
        }
        ModuleLinker(modules[i], plan.modules[i], tse, loadAddress, out, diagnostics).run();
    }

    // M residuais em ordem de endereço, para saída determinística.
    std::stable_sort(out.modificationRecords.begin(), out.modificationRecords.end(),
                     [](const ModificationRecord& a, const ModificationRecord& b) {
                         return a.originalAddress < b.originalAddress;
                     });

    // E: entrada do primeiro módulo; ausente se o primeiro não a declara.
    EndRecord end;
    end.location = modules.front().end.location;
    if (plan.entryImageOffset) {
        const std::int64_t entry = base + *plan.entryImageOffset;
        if (entry >= kAddressSpaceLimit) {
            diagnostics.push_back(makeDiagnostic(
                modules.front().end.location,
                "entry address lies outside the SIC/XE 24-bit address space",
                modules.front().end.originalText));
        } else {
            end.originalExecutionAddress = static_cast<std::uint32_t>(entry);
        }
    }
    out.end = std::move(end);

    if (diagnostics.empty()) {
        result.object = std::move(out);
    }
    return result;
}
