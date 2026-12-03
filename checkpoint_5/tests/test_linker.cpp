// ====================================================================
// Suite de Testes — Ligador e Ligador-Relocador SIC/XE (Checkpoint 5)
// Integrante 7 — Testes, Exemplos e Validacao
//
// Utiliza exclusivamente C++17 padrao e assert, consumindo apenas
// as APIs publicas do ligador e do parser do Checkpoint 4 sem alterar
// os modulos das demais partes.
//
// Cobertura:
//   1. Leitura (valid.obj legado, modulos D/R/M estendidos e diagnosticos)
//   2. Primeira passagem (posicionamento, lacunas, TSE rel/abs, E e erros)
//   3. Segunda passagem (referencia adiante, delta negativo, +/- e erros)
//   4. Campos de modificacao (formato 4, par, blocos contiguos e erros)
//   5. Caso de referencia e consumidor de referencia em multiplas bases
//   6. Integracao completa, CLI (codigos 0/1/2) e preservacao de saida
// ====================================================================

#include "LinkerObjectParser.h"
#include "LinkerPassOne.h"
#include "LinkerPassTwo.h"
#include "LinkerPipeline.h"
#include "LinkerTypes.h"
#include "LoaderTypes.h"
#include "ObjectParser.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace {

const std::filesystem::path kTestTempRoot = "build/test_tmp";
int g_passedTests = 0;

void recordTest(const std::string& name) {
    std::cout << "  [PASS] " << name << "\n";
    ++g_passedTests;
}

bool containsSubstring(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

bool hasDiag(const std::vector<LoaderDiagnostic>& diagnostics,
             const std::string& substring) {
    for (const LoaderDiagnostic& diagnostic : diagnostics) {
        if (containsSubstring(diagnostic.message, substring)) {
            return true;
        }
    }
    return false;
}

std::string readFileContents(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    assert(input.is_open());
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

void writeFileContents(const std::filesystem::path& path,
                       const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    assert(output.is_open());
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    output.flush();
    assert(output.good());
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}

const LinkSymbol* findSymbolInTse(const LinkSymbolTable& symbols,
                                  const std::string& name) {
    for (const LinkSymbol& symbol : symbols) {
        if (symbol.name == name) {
            return &symbol;
        }
    }
    return nullptr;
}

// Consumidor de referencia: simula o carregador relocador do CP4 aplicando uma base
// sobre a saida relocavel (H/T/M/E) para validar equivalencia com o ligador-relocador.
struct ReferenceLoadedImage {
    std::uint32_t origin = 0;
    std::uint32_t length = 0;
    std::map<std::uint32_t, std::uint8_t> memory;
    std::optional<std::uint32_t> executionAddress;
};

ReferenceLoadedImage applyReferenceLoad(const ParsedObject& object,
                                          std::uint32_t loadBase) {
    assert(object.header.has_value());
    assert(object.end.has_value());

    ReferenceLoadedImage image;
    const std::int64_t delta =
        static_cast<std::int64_t>(loadBase) -
        static_cast<std::int64_t>(object.header->originalStartAddress);
    image.origin = static_cast<std::uint32_t>(
        static_cast<std::int64_t>(object.header->originalStartAddress) + delta);
    image.length = object.header->programLength;

    for (const TextRecord& text : object.textRecords) {
        for (std::size_t i = 0; i < text.bytes.size(); ++i) {
            const std::uint32_t addr = static_cast<std::uint32_t>(
                static_cast<std::int64_t>(text.originalAddress) + delta +
                static_cast<std::int64_t>(i));
            assert(image.memory.find(addr) == image.memory.end());
            image.memory[addr] = text.bytes[i];
        }
    }

    for (const ModificationRecord& mod : object.modificationRecords) {
        const std::uint8_t width = mod.fieldLengthHalfBytes;
        assert(width >= 1 && width <= 6);
        const std::size_t byteCount = (static_cast<std::size_t>(width) + 1U) / 2U;
        const bool odd = (width % 2U) != 0U;
        const std::uint32_t fieldAddr = static_cast<std::uint32_t>(
            static_cast<std::int64_t>(mod.originalAddress) + delta);

        std::int64_t value = 0;
        for (std::size_t i = 0; i < byteCount; ++i) {
            const auto it = image.memory.find(fieldAddr + static_cast<std::uint32_t>(i));
            assert(it != image.memory.end());
            std::uint8_t byteVal = it->second;
            if (i == 0 && odd) {
                byteVal = static_cast<std::uint8_t>(byteVal & 0x0FU);
            }
            value = (value << 8U) | byteVal;
        }

        value += delta;
        const std::int64_t maxVal = (std::int64_t{1} << (4U * width)) - 1;
        assert(value >= 0 && value <= maxVal);

        std::int64_t remaining = value;
        for (std::size_t idx = byteCount; idx > 0; --idx) {
            const std::size_t i = idx - 1U;
            const std::uint8_t low = static_cast<std::uint8_t>(remaining & 0xFF);
            remaining >>= 8U;
            std::uint8_t& target = image.memory[fieldAddr + static_cast<std::uint32_t>(i)];
            if (i == 0 && odd) {
                target = static_cast<std::uint8_t>((target & 0xF0U) | (low & 0x0FU));
            } else {
                target = low;
            }
        }
    }

    if (object.end->originalExecutionAddress.has_value()) {
        image.executionAddress = static_cast<std::uint32_t>(
            static_cast<std::int64_t>(*object.end->originalExecutionAddress) + delta);
    }
    return image;
}

ReferenceLoadedImage extractLoadedImage(const ParsedObject& absoluteObject) {
    assert(absoluteObject.header.has_value());
    assert(absoluteObject.end.has_value());
    assert(absoluteObject.modificationRecords.empty());

    ReferenceLoadedImage image;
    image.origin = absoluteObject.header->originalStartAddress;
    image.length = absoluteObject.header->programLength;
    for (const TextRecord& text : absoluteObject.textRecords) {
        for (std::size_t i = 0; i < text.bytes.size(); ++i) {
            const std::uint32_t addr =
                text.originalAddress + static_cast<std::uint32_t>(i);
            image.memory[addr] = text.bytes[i];
        }
    }
    image.executionAddress = absoluteObject.end->originalExecutionAddress;
    return image;
}

int runCli(const std::string& args,
           const std::filesystem::path& stdoutFile,
           const std::filesystem::path& stderrFile) {
    std::string exe;
    if (std::filesystem::exists("linker")) {
        exe = "./linker";
    } else if (std::filesystem::exists("linker.exe")) {
        exe = "linker.exe";
    } else {
        assert(false && "Executavel linker ausente no diretorio corrente");
    }

    const std::string cmd =
        exe + " " + args + " > \"" + stdoutFile.string() + "\" 2> \"" +
        stderrFile.string() + "\"";
    const int rawStatus = std::system(cmd.c_str());
    assert(rawStatus != -1);
#ifndef _WIN32
    if (WIFEXITED(rawStatus)) {
        return WEXITSTATUS(rawStatus);
    }
    return -1;
#else
    return rawStatus;
#endif
}

// ====================================================================
// 1. TESTES DE LEITURA (LINKER OBJECT PARSER)
// ====================================================================
void testParser() {
    std::cout << "\n=== 1. Testes de Leitura (LinkerObjectParser) ===\n";

    // T01: Leitura de objeto legado do montador (checkpoint_2/examples/valid.obj)
    {
        const LinkModuleParseResult res =
            parseLinkModuleFile("../checkpoint_2/examples/valid.obj");
        assert(res.success());
        assert(res.module.has_value());
        const LinkModule& mod = *res.module;

        assert(mod.header.programName == "PROG");
        assert(mod.header.originalStartAddress == 0x001000U);
        assert(mod.header.programLength == 0x000035U);
        assert(mod.definitions.empty());
        assert(mod.references.empty());
        assert(mod.textRecords.size() == 3);
        assert(mod.modificationRecords.size() == 1);
        assert(mod.modificationRecords[0].record.originalAddress == 0x001017U);
        assert(mod.modificationRecords[0].record.fieldLengthHalfBytes == 5);
        assert(!mod.modificationRecords[0].term.has_value());
        assert(mod.end.originalExecutionAddress == std::optional<std::uint32_t>(0x001000U));
        recordTest("T01 Leitura: formato legado H/T/M/E de checkpoint_2/examples/valid.obj");
    }

    // T02: Leitura de modulos estendidos com D (relativo e absoluto), R e M com + / -
    {
        const LinkModuleParseResult resA = parseLinkModuleFile("examples/ref_a.obj");
        const LinkModuleParseResult resB = parseLinkModuleFile("examples/ref_b.obj");
        assert(resA.success());
        assert(resB.success());

        assert(resA.module->references.size() == 1);
        assert(resA.module->references[0].name == "EXT");
        assert(resA.module->modificationRecords.size() == 1);
        assert(resA.module->modificationRecords[0].term.has_value());
        assert(resA.module->modificationRecords[0].term->symbol == "EXT");
        assert(resA.module->modificationRecords[0].term->sign == LinkModificationSign::Add);

        assert(resB.module->definitions.size() == 1);
        assert(resB.module->definitions[0].name == "EXT");
        assert(resB.module->definitions[0].value == 0x002004U);
        assert(!resB.module->definitions[0].isAbsolute);
        assert(!resB.module->end.originalExecutionAddress.has_value());

        const LinkModuleParseResult absA = parseLinkModuleFile("examples/abs_cancel_a.obj");
        const LinkModuleParseResult absB = parseLinkModuleFile("examples/abs_cancel_b.obj");
        assert(absA.success());
        assert(absB.success());
        assert(absA.module->references.size() == 3);
        assert(absA.module->modificationRecords[2].term->sign == LinkModificationSign::Subtract);
        assert(absB.module->definitions.size() == 3);
        assert(absB.module->definitions[0].name == "KABS");
        assert(absB.module->definitions[0].value == 0x000123U);
        assert(absB.module->definitions[0].isAbsolute);
        assert(!absB.module->definitions[1].isAbsolute);
        recordTest("T02 Leitura: modulos estendidos com D relativo/absoluto, R e M +/-");
    }

    // T03: Diagnosticos de erro de leitura com arquivo e linha exatos
    {
        const LinkModuleParseResult errRes = parseLinkModuleFile("examples/error_syntax.obj");
        assert(!errRes.success());
        assert(!errRes.module.has_value());
        assert(hasDiag(errRes.diagnostics, "invalid D record"));
        assert(hasDiag(errRes.diagnostics, "invalid T record"));
        assert(hasDiag(errRes.diagnostics, "D and R records must precede T and M"));
        assert(hasDiag(errRes.diagnostics, "invalid M record"));

        bool checkedLines = false;
        for (const LoaderDiagnostic& diag : errRes.diagnostics) {
            assert(diag.where.file == "examples/error_syntax.obj");
            if (containsSubstring(diag.message, "invalid D record")) {
                assert(diag.where.line == 2);
                checkedLines = true;
            }
            if (containsSubstring(diag.message, "invalid T record")) {
                assert(diag.where.line == 3);
            }
            if (containsSubstring(diag.message, "D and R records must precede")) {
                assert(diag.where.line == 4);
            }
            if (containsSubstring(diag.message, "invalid M record")) {
                assert(diag.where.line == 5);
            }
        }
        assert(checkedLines);

        const LinkModuleParseResult missingRes =
            parseLinkModuleFile("examples/arquivo_inexistente.obj");
        assert(!missingRes.success());
        assert(hasDiag(missingRes.diagnostics, "could not open object file"));
        recordTest("T03 Leitura: hex invalido, contagem divergente e localizacao de diagnostico");
    }
}

// ====================================================================
// 2. TESTES DA PRIMEIRA PASSAGEM (LINKER PASS ONE)
// ====================================================================
void testPassOne() {
    std::cout << "\n=== 2. Testes da Primeira Passagem (TSE e Posicionamento) ===\n";

    // T04: Posicionamento pelo comprimento de H (com lacunas) e TSE (relativo e absoluto)
    {
        const LinkModuleParseResult pA = parseLinkModuleFile("examples/ref_a.obj");
        const LinkModuleParseResult pB = parseLinkModuleFile("examples/ref_b.obj");
        assert(pA.success() && pB.success());

        const LinkPassOneResult pass1 = runLinkPassOne({*pA.module, *pB.module});
        assert(pass1.success());
        const LinkPlan& plan = *pass1.plan;

        assert(plan.modules.size() == 2);
        assert(plan.modules[0].imageOffset == 0x000000U);
        assert(plan.modules[0].programLength == 0x000010U);
        assert(plan.modules[1].imageOffset == 0x000010U);
        assert(plan.modules[1].programLength == 0x000010U);
        assert(plan.totalLength == 0x000020U);
        assert(plan.entryImageOffset == std::optional<std::uint32_t>(0x000000U));

        const LinkSymbol* extSym = findSymbolInTse(plan.symbols, "EXT");
        assert(extSym != nullptr);
        assert(!extSym->isAbsolute);
        assert(extSym->value == 0x000014U);
        assert(extSym->definingModuleIndex == 1);

        const LinkModuleParseResult absA = parseLinkModuleFile("examples/abs_cancel_a.obj");
        const LinkModuleParseResult absB = parseLinkModuleFile("examples/abs_cancel_b.obj");
        assert(absA.success() && absB.success());
        const LinkPassOneResult absPass1 = runLinkPassOne({*absA.module, *absB.module});
        assert(absPass1.success());

        const LinkSymbol* kabsSym = findSymbolInTse(absPass1.plan->symbols, "KABS");
        const LinkSymbol* sym1 = findSymbolInTse(absPass1.plan->symbols, "SYM1");
        const LinkSymbol* sym2 = findSymbolInTse(absPass1.plan->symbols, "SYM2");
        assert(kabsSym != nullptr && kabsSym->isAbsolute && kabsSym->value == 0x000123U);
        assert(sym1 != nullptr && !sym1->isAbsolute && sym1->value == 0x000012U);
        assert(sym2 != nullptr && !sym2->isAbsolute && sym2->value == 0x00001AU);
        recordTest("T04 Passagem 1: posicionamento com lacunas e TSE (relativo e absoluto)");
    }

    // T05: Regra de entrada E (primeiro E vazio mantem entrada ausente mesmo com segundo E)
    {
        const LinkModuleParseResult m1 = parseLinkModuleText(
            "HM1    001000000008\n"
            "T00100003010001\n"
            "E\n",
            "m1.obj");
        const LinkModuleParseResult m2 = parseLinkModuleText(
            "HM2    002000000008\n"
            "T00200403010002\n"
            "E002004\n",
            "m2.obj");
        assert(m1.success() && m2.success());

        const LinkPassOneResult pass1Empty = runLinkPassOne({*m1.module, *m2.module});
        assert(pass1Empty.success());
        assert(!pass1Empty.plan->entryImageOffset.has_value());

        const LinkModuleParseResult m1WithEntry = parseLinkModuleText(
            "HM1    001000000008\n"
            "T00100403010001\n"
            "E001004\n",
            "m1_entry.obj");
        assert(m1WithEntry.success());
        const LinkPassOneResult pass1Entry =
            runLinkPassOne({*m1WithEntry.module, *m2.module});
        assert(pass1Entry.success());
        assert(pass1Entry.plan->entryImageOffset == std::optional<std::uint32_t>(0x000004U));
        recordTest("T05 Passagem 1: entrada E do primeiro modulo e caso de primeiro E vazio");
    }

    // T06: Rejeicao de definicao duplicada, enderecos fora da secao, sobreposicao e limites
    {
        const LinkModuleParseResult dup1 = parseLinkModuleText(
            "HA     001000000010\n"
            "DSYM   001000\n"
            "E001000\n",
            "dup1.obj");
        const LinkModuleParseResult dup2 = parseLinkModuleText(
            "HB     002000000010\n"
            "DSYM   002002\n"
            "E\n",
            "dup2.obj");
        assert(dup1.success() && dup2.success());
        const LinkPassOneResult dupRes = runLinkPassOne({*dup1.module, *dup2.module});
        assert(!dupRes.success());
        assert(hasDiag(dupRes.diagnostics, "duplicate external symbol in TSE"));

        const LinkModuleParseResult badRanges = parseLinkModuleText(
            "HBAD   001000000006\n"
            "DOUT   001008\n"
            "T0010000401000102\n"
            "T00100203AABBCC\n"
            "T00100503DDEEFF\n"
            "E001009\n",
            "bad_ranges.obj");
        assert(badRanges.success());
        const LinkPassOneResult badRangesRes = runLinkPassOne({*badRanges.module});
        assert(!badRangesRes.success());
        assert(hasDiag(badRangesRes.diagnostics, "relative D symbol lies outside"));
        assert(hasDiag(badRangesRes.diagnostics, "T record overlaps"));
        assert(hasDiag(badRangesRes.diagnostics, "T record lies outside"));
        assert(hasDiag(badRangesRes.diagnostics, "E record address lies outside"));

        const LinkModuleParseResult big1 = parseLinkModuleText(
            "HBIG1  000000800000\n"
            "E000000\n",
            "big1.obj");
        const LinkModuleParseResult big2 = parseLinkModuleText(
            "HBIG2  000000800000\n"
            "E\n",
            "big2.obj");
        assert(big1.success() && big2.success());
        const LinkPassOneResult limitRes = runLinkPassOne({*big1.module, *big2.module});
        assert(!limitRes.success());
        assert(hasDiag(limitRes.diagnostics, "linked image length exceeds"));
        recordTest("T06 Passagem 1: simbolo duplicado, fora de secao, sobreposicao e limites");
    }
}

// ====================================================================
// 3. TESTES DA SEGUNDA PASSAGEM (LINKER PASS TWO)
// ====================================================================
void testPassTwo() {
    std::cout << "\n=== 3. Testes da Segunda Passagem (Resolucao e Coeficientes) ===\n";

    // T07: Referencia adiante, M local com delta negativo, termo absoluto e cancelamento (coeff 0)
    {
        // Delta negativo em M local: valid.obj tem origem 0x1000 e vai para 0x0000 (delta = -0x1000)
        const LinkModuleParseResult validMod =
            parseLinkModuleFile("../checkpoint_2/examples/valid.obj");
        assert(validMod.success());
        const LinkPassOneResult validPass1 = runLinkPassOne({*validMod.module});
        assert(validPass1.success());

        const LinkPassTwoResult validReloc =
            runLinkPassTwo({*validMod.module}, *validPass1.plan, std::nullopt);
        assert(validReloc.success());
        assert(validReloc.object->header->originalStartAddress == 0x000000U);
        // +JSUB SUBR em 0x1016..0x1019 (4B 10 10 1D) -> 0x0016..0x0019 com 4B 10 00 1D
        assert(validReloc.object->textRecords[0].originalAddress == 0x000000U);
        assert(validReloc.object->textRecords[0].bytes[22] == 0x4BU);
        assert(validReloc.object->textRecords[0].bytes[23] == 0x10U);
        assert(validReloc.object->textRecords[0].bytes[24] == 0x00U);
        assert(validReloc.object->textRecords[0].bytes[25] == 0x1DU);
        assert(validReloc.object->modificationRecords.size() == 1);
        assert(validReloc.object->modificationRecords[0].originalAddress == 0x000017U);

        // Absoluto (KABS = 0x000123) + cancelamento relativo (+SYM2 - SYM1 -> coeff 0)
        const LinkModuleParseResult absA = parseLinkModuleFile("examples/abs_cancel_a.obj");
        const LinkModuleParseResult absB = parseLinkModuleFile("examples/abs_cancel_b.obj");
        assert(absA.success() && absB.success());
        const LinkPassOneResult absPass1 = runLinkPassOne({*absA.module, *absB.module});
        assert(absPass1.success());

        const LinkPassTwoResult absReloc =
            runLinkPassTwo({*absA.module, *absB.module}, *absPass1.plan, std::nullopt);
        const LinkPassTwoResult absFixed =
            runLinkPassTwo({*absA.module, *absB.module}, *absPass1.plan, 0x003000U);
        assert(absReloc.success() && absFixed.success());

        // Coeficiente 0: nenhum M pendente em ambos os modos e bytes identicos (000123 e 00000D)
        assert(absReloc.object->modificationRecords.empty());
        assert(absFixed.object->modificationRecords.empty());
        const std::vector<std::uint8_t> expectedBytes = {0x00, 0x01, 0x23, 0x00, 0x00, 0x0D};
        assert(absReloc.object->textRecords[0].bytes == expectedBytes);
        assert(absFixed.object->textRecords[0].bytes == expectedBytes);
        assert(absReloc.object->textRecords[0].originalAddress == 0x000000U);
        assert(absFixed.object->textRecords[0].originalAddress == 0x003000U);
        recordTest("T07 Passagem 2: delta negativo local, termo absoluto e cancelamento (coeff 0)");
    }

    // T08: Simbolo indefinido, ausente de R e coeficiente != 0/1 rejeitado em ambos os modos
    {
        const LinkModuleParseResult undefMod = parseLinkModuleFile("examples/error_undef.obj");
        assert(undefMod.success());
        const LinkPassOneResult undefPass1 = runLinkPassOne({*undefMod.module});
        assert(undefPass1.success());
        const LinkPassTwoResult undefPass2 =
            runLinkPassTwo({*undefMod.module}, *undefPass1.plan, std::nullopt);
        assert(!undefPass2.success());
        assert(hasDiag(undefPass2.diagnostics, "undefined external symbol"));

        const LinkModuleParseResult noRefMod = parseLinkModuleText(
            "HNOREF 001000000010\n"
            "DEXT   001004\n"
            "T001000044B100000\n"
            "M00100105+EXT   \n"
            "E001000\n",
            "no_ref.obj");
        assert(noRefMod.success());
        const LinkPassOneResult noRefPass1 = runLinkPassOne({*noRefMod.module});
        assert(noRefPass1.success());
        const LinkPassTwoResult noRefPass2 =
            runLinkPassTwo({*noRefMod.module}, *noRefPass1.plan, std::nullopt);
        assert(!noRefPass2.success());
        assert(hasDiag(noRefPass2.diagnostics, "not declared in R record"));

        // Coeficiente 2 (+EXT + EXT) e coeficiente -1 (-EXT) rejeitados em ambos os modos
        const LinkModuleParseResult coeffTwoMod = parseLinkModuleText(
            "HC2    001000000010\n"
            "DEXT   001004\n"
            "REXT   \n"
            "T001000044B100000\n"
            "M00100105+EXT   \n"
            "M00100105+EXT   \n"
            "E001000\n",
            "coeff2.obj");
        const LinkModuleParseResult coeffNegMod = parseLinkModuleText(
            "HCNEG  001000000010\n"
            "DEXT   001004\n"
            "REXT   \n"
            "T001000044B10000F\n"
            "M00100105-EXT   \n"
            "E001000\n",
            "coeff_neg.obj");
        assert(coeffTwoMod.success() && coeffNegMod.success());

        const LinkPassOneResult p1Two = runLinkPassOne({*coeffTwoMod.module});
        const LinkPassOneResult p1Neg = runLinkPassOne({*coeffNegMod.module});
        assert(p1Two.success() && p1Neg.success());

        for (const std::optional<std::uint32_t> base :
             {std::optional<std::uint32_t>(std::nullopt), std::optional<std::uint32_t>(0x003000U)}) {
            const LinkPassTwoResult rTwo = runLinkPassTwo({*coeffTwoMod.module}, *p1Two.plan, base);
            const LinkPassTwoResult rNeg = runLinkPassTwo({*coeffNegMod.module}, *p1Neg.plan, base);
            assert(!rTwo.success());
            assert(!rNeg.success());
            assert(hasDiag(rTwo.diagnostics, "invalid relocation base coefficient"));
            assert(hasDiag(rNeg.diagnostics, "invalid relocation base coefficient"));
        }
        recordTest("T08 Passagem 2: indefinido, ausente de R e coeficiente invalido nos 2 modos");
    }
}

// ====================================================================
// 4. CAMPOS DE MODIFICACAO (FORMATO 4, LARGURA PAR, BLOCOS CONTIGUOS)
// ====================================================================
void testModificationFields() {
    std::cout << "\n=== 4. Campos de Modificacao e Validacoes ===\n";

    // T09: Nibble alto preservado (xbpe=9), largura par (04 e 06), bytes intactos e 2 T contiguos
    {
        const LinkModuleParseResult mA = parseLinkModuleText(
            "HFMT   001000000010\n"
            "REXT   \n"
            "T001000024B90\n"
            "T001002020003\n"
            "T00100405AABB000010\n"
            "M00100105+EXT   \n"
            "M00100606+EXT   \n"
            "E001000\n",
            "fmt_split.obj");
        const LinkModuleParseResult mB = parseLinkModuleText(
            "HTAR   002000000010\n"
            "DEXT   002004\n"
            "T002004034F0000\n"
            "E\n",
            "tar.obj");
        assert(mA.success() && mB.success());

        const LinkPassOneResult p1 = runLinkPassOne({*mA.module, *mB.module});
        assert(p1.success());
        const LinkPassTwoResult p2 =
            runLinkPassTwo({*mA.module, *mB.module}, *p1.plan, 0x003000U);
        assert(p2.success());

        // EXT = 0x000014; na base 0x003000 -> 0x003014
        // Campo 1 (cruzando T1 e T2): 4B 90 00 03 + 0x003014 = 4B 90 30 17 (nibble 9 preservado!)
        assert((p2.object->textRecords[0].bytes == std::vector<std::uint8_t>{0x4B, 0x90}));
        assert((p2.object->textRecords[1].bytes == std::vector<std::uint8_t>{0x30, 0x17}));
        // Campo 2 (largura par 06): AA BB intactos + 00 00 10 + 0x003014 = 00 30 24
        assert((p2.object->textRecords[2].bytes ==
                std::vector<std::uint8_t>{0xAA, 0xBB, 0x00, 0x30, 0x24}));
        recordTest("T09 Modificacoes: flags formato 4, largura par, bytes intactos e T contiguos");
    }

    // T10: Largura fora de 1..6, estouro, sobreposicao parcial e modificacao em lacuna
    {
        const LinkModuleParseResult badWidth = parseLinkModuleText(
            "HWID   001000000010\n"
            "T0010000400000000\n"
            "M00100007\n"
            "E001000\n",
            "bad_width.obj");
        assert(badWidth.success());
        const LinkPassOneResult p1Width = runLinkPassOne({*badWidth.module});
        assert(p1Width.success());
        const LinkPassTwoResult p2Width =
            runLinkPassTwo({*badWidth.module}, *p1Width.plan, std::nullopt);
        assert(!p2Width.success());
        assert(hasDiag(p2Width.diagnostics, "between 1 and 6 half-bytes"));

        const LinkModuleParseResult overflowMod = parseLinkModuleText(
            "HOVF   001000000010\n"
            "T001000044B1FFFF0\n"
            "M00100105\n"
            "E001000\n",
            "ovf.obj");
        assert(overflowMod.success());
        const LinkPassOneResult p1Ovf = runLinkPassOne({*overflowMod.module});
        assert(p1Ovf.success());
        const LinkPassTwoResult p2Ovf =
            runLinkPassTwo({*overflowMod.module}, *p1Ovf.plan, 0x002000U);
        assert(!p2Ovf.success());
        assert(hasDiag(p2Ovf.diagnostics, "does not fit in the M record width"));

        const LinkModuleParseResult overlapMods = parseLinkModuleText(
            "HOVLP  001000000010\n"
            "T0010000400000000\n"
            "M00100004\n"
            "M00100104\n"
            "E001000\n",
            "partial_overlap.obj");
        assert(overlapMods.success());
        const LinkPassOneResult p1Ov = runLinkPassOne({*overlapMods.module});
        assert(p1Ov.success());
        const LinkPassTwoResult p2Ov =
            runLinkPassTwo({*overlapMods.module}, *p1Ov.plan, std::nullopt);
        assert(!p2Ov.success());
        assert(hasDiag(p2Ov.diagnostics, "partially overlap"));

        const LinkModuleParseResult gapMod = parseLinkModuleText(
            "HGAP   001000000010\n"
            "T001000024B10\n"
            "T001004020000\n"
            "M00100105\n"
            "E001000\n",
            "gap_mod.obj");
        assert(gapMod.success());
        const LinkPassOneResult p1Gap = runLinkPassOne({*gapMod.module});
        assert(p1Gap.success());
        const LinkPassTwoResult p2Gap =
            runLinkPassTwo({*gapMod.module}, *p1Gap.plan, std::nullopt);
        assert(!p2Gap.success());
        assert(hasDiag(p2Gap.diagnostics, "not fully covered by T records"));
        recordTest("T10 Modificacoes: largura invalida, estouro, sobreposicao parcial e lacuna");
    }
}

// ====================================================================
// 5. CASO DE REFERENCIA E CONSUMIDOR DE REFERENCIA
// ====================================================================
void testReferenceCaseAndConsumer() {
    std::cout << "\n=== 5. Caso de Referencia e Consumidor de Carga ===\n";

    const std::filesystem::path dir = kTestTempRoot / "reference";
    std::filesystem::create_directories(dir);
    const std::filesystem::path relocPath = dir / "ref_ligador.obj";
    const std::filesystem::path base3000Path = dir / "ref_3000.obj";
    const std::filesystem::path base0800Path = dir / "ref_0800.obj";
    const std::filesystem::path base0000Path = dir / "ref_0000.obj";

    // T11: Caso de referencia (A + B) nos dois modos e distincao entre base omitida e zero
    {
        const LinkResult rReloc =
            runLinker({"examples/ref_a.obj", "examples/ref_b.obj"}, relocPath.string(), std::nullopt);
        const LinkResult r3000 =
            runLinker({"examples/ref_a.obj", "examples/ref_b.obj"}, base3000Path.string(), 0x003000U);
        const LinkResult r0800 =
            runLinker({"examples/ref_a.obj", "examples/ref_b.obj"}, base0800Path.string(), 0x000800U);
        const LinkResult r0000 =
            runLinker({"examples/ref_a.obj", "examples/ref_b.obj"}, base0000Path.string(), 0x000000U);

        assert(rReloc.success() && r3000.success() && r0800.success() && r0000.success());
        assert(rReloc.origin == 0x000000U && rReloc.length == 0x000020U);
        assert(r3000.origin == 0x003000U && r3000.length == 0x000020U);
        assert(r0800.origin == 0x000800U && r0800.length == 0x000020U);
        assert(r0000.origin == 0x000000U && r0000.length == 0x000020U);

        const std::vector<std::string> linesReloc = splitLines(readFileContents(relocPath));
        assert((linesReloc == std::vector<std::string>{
            "HA     000000000020",
            "T000000044B100017",
            "T000014034F0000",
            "M00000105",
            "E000000"
        }));

        const std::vector<std::string> lines3000 = splitLines(readFileContents(base3000Path));
        assert((lines3000 == std::vector<std::string>{
            "HA     003000000020",
            "T003000044B103017",
            "T003014034F0000",
            "E003000"
        }));

        const std::vector<std::string> lines0800 = splitLines(readFileContents(base0800Path));
        assert((lines0800 == std::vector<std::string>{
            "HA     000800000020",
            "T000800044B100817",
            "T000814034F0000",
            "E000800"
        }));

        // Base explicita 0x000000 difere da base omitida por NAO emitir registro M residual
        const std::vector<std::string> lines0000 = splitLines(readFileContents(base0000Path));
        assert((lines0000 == std::vector<std::string>{
            "HA     000000000020",
            "T000000044B100017",
            "T000014034F0000",
            "E000000"
        }));
        recordTest("T11 Caso de referencia: ligador, ligador-relocador (3000/0800) e base 0");
    }

    // T12: Consumidor de referencia aplica base sobre saida relocavel e iguala modo absoluto
    {
        const ObjectParseResult relParsed = parseObjectFile(relocPath.string());
        assert(relParsed.success());

        for (const auto& pair : std::vector<std::pair<std::uint32_t, std::filesystem::path>>{
                 {0x003000U, base3000Path},
                 {0x000800U, base0800Path},
                 {0x000000U, base0000Path}}) {
            const ObjectParseResult absParsed = parseObjectFile(pair.second.string());
            assert(absParsed.success());

            const ReferenceLoadedImage loadedFromReloc =
                applyReferenceLoad(*relParsed.object, pair.first);
            const ReferenceLoadedImage loadedFromAbs =
                extractLoadedImage(*absParsed.object);

            assert(loadedFromReloc.origin == loadedFromAbs.origin);
            assert(loadedFromReloc.length == loadedFromAbs.length);
            assert(loadedFromReloc.executionAddress == loadedFromAbs.executionAddress);
            assert(loadedFromReloc.memory == loadedFromAbs.memory);
        }
        recordTest("T12 Consumidor de referencia: equivalencia apos carga nas bases 3000, 0800 e 0");
    }
}

// ====================================================================
// 6. INTEGRACAO COMPLETA, CLI (0/1/2) E PRESERVACAO DE SAIDA
// ====================================================================
void testIntegrationAndCli() {
    std::cout << "\n=== 6. Integracao, CLI e Preservacao de Saida ===\n";

    const std::filesystem::path dir = kTestTempRoot / "integration";
    std::filesystem::create_directories(dir);

    // T13: Objeto legado valid.obj nos dois modos e equivalencia com consumidor de referencia
    {
        const std::filesystem::path legReloc = dir / "legacy_reloc.obj";
        const std::filesystem::path leg2500 = dir / "legacy_2500.obj";

        const LinkResult r1 = runLinker({"../checkpoint_2/examples/valid.obj"},
                                        legReloc.string(), std::nullopt);
        const LinkResult r2 = runLinker({"../checkpoint_2/examples/valid.obj"},
                                        leg2500.string(), 0x002500U);
        assert(r1.success() && r2.success());

        const ObjectParseResult p1 = parseObjectFile(legReloc.string());
        const ObjectParseResult p2 = parseObjectFile(leg2500.string());
        assert(p1.success() && p2.success());

        for (const TextRecord& text : p1.object->textRecords) {
            assert(text.bytes.size() <= 30U);
        }
        const ReferenceLoadedImage img1 = applyReferenceLoad(*p1.object, 0x002500U);
        const ReferenceLoadedImage img2 = extractLoadedImage(*p2.object);
        assert(img1.origin == img2.origin);
        assert(img1.length == img2.length);
        assert(img1.executionAddress == img2.executionAddress);
        assert(img1.memory == img2.memory);
        recordTest("T13 Integracao: ligacao do objeto legado valid.obj equivalente nos 2 modos");
    }

    // T14: Preservacao byte a byte da saida valida anterior em falhas e bloqueio de sobrescrita
    {
        const std::filesystem::path protectedOut = dir / "protected.obj";
        const LinkResult okRes = runLinker({"examples/ref_a.obj", "examples/ref_b.obj"},
                                           protectedOut.string(), std::nullopt);
        assert(okRes.success());
        const std::string originalBytes = readFileContents(protectedOut);

        const LinkResult failUndef = runLinker({"examples/error_undef.obj"},
                                               protectedOut.string(), std::nullopt);
        assert(!failUndef.success());
        assert(readFileContents(protectedOut) == originalBytes);

        const LinkResult failSyntax = runLinker({"examples/error_syntax.obj"},
                                                protectedOut.string(), 0x001000U);
        assert(!failSyntax.success());
        assert(readFileContents(protectedOut) == originalBytes);

        const std::filesystem::path copyInput = dir / "copy_a.obj";
        writeFileContents(copyInput, readFileContents("examples/ref_a.obj"));
        const std::string inputBefore = readFileContents(copyInput);
        const LinkResult failOverwrite =
            runLinker({copyInput.string(), "examples/ref_b.obj"},
                      copyInput.string(), std::nullopt);
        assert(!failOverwrite.success());
        assert(hasDiag(failOverwrite.diagnostics, "overwrite"));
        assert(readFileContents(copyInput) == inputBefore);

        const LinkResult failIo = runLinker(
            {"examples/ref_a.obj", "examples/ref_b.obj"},
            (dir / "dir_inexistente" / "out.obj").string(), std::nullopt);
        assert(!failIo.success());
        recordTest("T14 Preservacao: falhas e sobrescrita de entrada preservam saida anterior");
    }

    // T15: Interface de terminal (codigos 0, 1, 2) e preservacao via CLI
    {
        const std::filesystem::path cliOut = dir / "cli_out.obj";
        const std::filesystem::path cliZero = dir / "cli_zero.obj";
        const std::filesystem::path stdoutFile = dir / "stdout.log";
        const std::filesystem::path stderrFile = dir / "stderr.log";

        // Codigo 0: --help, ligador, ligador-relocador (3000) e base explicita zero
        assert(runCli("--help", stdoutFile, stderrFile) == 0);

        const int rcLink = runCli(
            "examples/ref_a.obj examples/ref_b.obj -o \"" + cliOut.string() + "\"",
            stdoutFile, stderrFile);
        assert(rcLink == 0);
        assert(containsSubstring(readFileContents(stdoutFile), "Modo: ligador\n"));
        const std::string validCliContent = readFileContents(cliOut);

        const int rcReloc = runCli(
            "examples/ref_a.obj examples/ref_b.obj -o \"" + cliOut.string() +
                "\" --load-address 3000",
            stdoutFile, stderrFile);
        assert(rcReloc == 0);
        assert(containsSubstring(readFileContents(stdoutFile), "Modo: ligador-relocador"));
        const std::string validCli3000 = readFileContents(cliOut);

        const int rcZero = runCli(
            "examples/ref_a.obj examples/ref_b.obj -o \"" + cliZero.string() +
                "\" --load-address 0",
            stdoutFile, stderrFile);
        assert(rcZero == 0);
        assert(containsSubstring(readFileContents(stdoutFile), "Modo: ligador-relocador"));
        assert(containsSubstring(readFileContents(cliZero), "M00000105") == false);
        assert(validCliContent != validCli3000);

        // Codigo 1: falha de ligacao preserva cliOut byte a byte; erro de escrita retorna 1
        const int rcFailLink = runCli(
            "examples/error_undef.obj -o \"" + cliOut.string() + "\"",
            stdoutFile, stderrFile);
        assert(rcFailLink == 1);
        assert(readFileContents(cliOut) == validCli3000);

        const int rcFailIo = runCli(
            "examples/ref_a.obj examples/ref_b.obj -o \"" +
                (dir / "no_such_dir" / "out.obj").string() + "\"",
            stdoutFile, stderrFile);
        assert(rcFailIo == 1);

        // Codigo 2: uso invalido e endereco de carga malformado
        assert(runCli("", stdoutFile, stderrFile) == 2);
        assert(runCli("examples/ref_a.obj", stdoutFile, stderrFile) == 2);
        assert(runCli("examples/ref_a.obj -o \"" + cliOut.string() + "\" --load-address ZZ",
                      stdoutFile, stderrFile) == 2);
        assert(runCli("examples/ref_a.obj -o \"" + cliOut.string() + "\" --load-address 1000000",
                      stdoutFile, stderrFile) == 2);
        assert(runCli("examples/ref_a.obj -o \"" + cliOut.string() +
                          "\" --load-address 10 --load-address 20",
                      stdoutFile, stderrFile) == 2);
        recordTest("T15 CLI: codigos de saida 0, 1 e 2 e preservacao de arquivo anterior");
    }
}

} // namespace

int main() {
    std::error_code ec;
    std::filesystem::remove_all(kTestTempRoot, ec);

    std::cout << "====================================================\n";
    std::cout << " SUITE DE TESTES DO LIGADOR SIC/XE (CKPT 5)         \n";
    std::cout << "====================================================\n";

    testParser();
    testPassOne();
    testPassTwo();
    testModificationFields();
    testReferenceCaseAndConsumer();
    testIntegrationAndCli();

    std::filesystem::remove_all(kTestTempRoot, ec);

    std::cout << "\n====================================================\n";
    std::cout << " SUCESSO: Todos os " << g_passedTests << " testes foram aprovados!\n";
    std::cout << "====================================================\n";
    return 0;
}
