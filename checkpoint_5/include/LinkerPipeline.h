#pragma once

#include "LoaderTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Resultado final da execução do ligador / ligador-relocador (Integrante 5).
// Compatível diretamente com a CLI de checkpoint_5/main.cpp (Integrante 6).
struct LinkResult {
    std::string outputPath;
    std::size_t moduleCount = 0;
    std::uint32_t origin = 0;
    std::uint32_t length = 0;
    std::optional<std::uint32_t> executionAddress;
    std::vector<LoaderDiagnostic> diagnostics;
    bool linked = false;

    bool success() const noexcept {
        return linked && diagnostics.empty();
    }

    explicit operator bool() const noexcept {
        return success();
    }
};

// Resultado da validação e serialização de um ParsedObject para o formato fixo H/T/M/E.
struct ObjectSerializeResult {
    std::optional<std::string> text;
    std::vector<LoaderDiagnostic> diagnostics;

    bool success() const noexcept {
        return text.has_value() && diagnostics.empty();
    }
};

// Fachada pública obrigatória do ligador (Integrante 5):
// 1. Impede que `output` sobrescreva qualquer arquivo em `inputs`.
// 2. Lê todos os módulos de `inputs` na ordem fornecida via LinkerObjectParser.
// 3. Só chama a primeira passagem (LinkerPassOne) após todas as leituras terem sucesso.
// 4. Só chama a segunda passagem (LinkerPassTwo) após receber um plano válido com a TSE,
//    repassando `loadAddress` exatamente como recebido (base ausente = modo ligador;
//    base explícita, inclusive 0 = modo ligador-relocador).
// 5. Valida e serializa o objeto H/T/M/E (T <= 30 bytes, sem preencher lacunas,
//    E com entrada opcional) e grava de forma atômica via arquivo temporário,
//    preservando qualquer saída válida anterior em caso de falha.
LinkResult runLinker(const std::vector<std::string>& inputs,
                     const std::string& output,
                     std::optional<std::uint32_t> loadAddress = std::nullopt);

// Valida e serializa um ParsedObject no formato H/T/M/E compatível com
// ObjectProgram::toText() (Checkpoint 2) e parseObjectFile()/parseObjectText() (Checkpoint 4).
ObjectSerializeResult serializeLinkedObject(
    const ParsedObject& object,
    const std::string& sourceName = "<output>");

// Valida, serializa e publica atomicamente um ParsedObject em `output`,
// preservando qualquer arquivo anterior intacto caso ocorra erro de validação ou I/O.
LinkResult writeLinkedObject(const ParsedObject& object,
                             const std::string& output,
                             std::size_t moduleCount = 1);
