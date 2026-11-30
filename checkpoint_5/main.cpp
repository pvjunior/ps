// Checkpoint 5 - Interface de terminal do ligador SIC/XE (Parte 6).
#include "LinkerPipeline.h"
#include <charconv>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {
constexpr std::uint32_t MAX_OBJECT_ADDRESS = 0xFFFFFF;

struct CliOptions {
    std::vector<std::string> inputs;
    std::string output;
    std::optional<std::uint32_t> loadAddress;
};

void printUsage(std::ostream& out, const char* executable) {
    out << "Uso: " << executable
        << " modulo1.obj [modulo2.obj ...] -o saida.obj [--load-address HEX]\n"
        << "Sem --load-address: ligador. Com a opcao: ligador-relocador.\n";
}

bool parseHexAddress(std::string_view text, std::uint32_t& value) {
    if (text.size() >= 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) text.remove_prefix(2);
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value, 16);
    return result.ec == std::errc{} && result.ptr == end &&
           value <= MAX_OBJECT_ADDRESS;
}

bool isPath(std::string_view text) {
    return !text.empty() && text.front() != '-';
}

bool parseArguments(int argc, char* argv[], CliOptions& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "-o") {
            if (!options.output.empty() || i + 1 >= argc ||
                !isPath(argv[i + 1])) return false;
            options.output = argv[++i];
        } else if (arg == "--load-address") {
            std::uint32_t address = 0;
            if (options.loadAddress.has_value() || i + 1 >= argc ||
                !parseHexAddress(argv[i + 1], address)) return false;
            options.loadAddress = address; // Zero explicito nao e ausencia.
            ++i;
        } else {
            if (!isPath(arg)) return false;
            options.inputs.emplace_back(arg);
        }
    }
    return !options.inputs.empty() && !options.output.empty();
}

std::string hexAddress(std::uint32_t address) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << std::setw(6)
        << std::setfill('0') << address;
    return out.str();
}

void printDiagnostics(const std::vector<LoaderDiagnostic>& diagnostics) {
    for (const auto& diagnostic : diagnostics) {
        std::cerr << (diagnostic.where.file.empty() ? "<desconhecido>"
                                                    : diagnostic.where.file)
                  << ':' << diagnostic.where.line << ": "
                  << diagnostic.message << '\n';
    }
}

int run(const CliOptions& options) {
    const auto result = runLinker(options.inputs, options.output,
                                  options.loadAddress);
    printDiagnostics(result.diagnostics);
    if (!result.success()) {
        std::cerr << "ERRO: ligacao nao concluida.\n";
        return 1;
    }
    std::cout << "Ligacao concluida com sucesso.\n"
              << "Modo: " << (options.loadAddress.has_value()
                                  ? "ligador-relocador" : "ligador") << '\n'
              << "Modulos: " << result.moduleCount << '\n'
              << "Origem: " << hexAddress(result.origin) << '\n'
              << "Comprimento: " << hexAddress(result.length) << '\n'
              << "Endereco de entrada: ";
    if (result.executionAddress.has_value()) {
        std::cout << hexAddress(*result.executionAddress);
    } else {
        std::cout << "nao informado";
    }
    std::cout << "\nObjeto: " << result.outputPath << '\n';
    return 0;
}
} // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && (std::string_view(argv[1]) == "--help" ||
                      std::string_view(argv[1]) == "-h")) {
        printUsage(std::cout, argv[0]);
        return 0;
    }
    CliOptions options;
    if (!parseArguments(argc, argv, options)) {
        std::cerr << "ERRO: argumentos invalidos.\n";
        printUsage(std::cerr, argv[0]);
        return 2;
    }
    try {
        return run(options);
    } catch (const std::exception& error) {
        std::cerr << "<ligador>:0: " << error.what() << '\n';
        return 1;
    }
}
