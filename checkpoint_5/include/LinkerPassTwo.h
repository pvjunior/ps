#pragma once

#include "LinkerTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

// Segunda passagem do ligador (Integrante 4).
//
// Entrada:
//   - `modules`: módulos lidos, na ordem da linha de comando;
//   - `plan`: plano validado da primeira passagem (posicionamento + TSE);
//   - `loadAddress`: base de carga. `std::nullopt` = modo ligador (saída com
//     origem zero e M locais residuais); qualquer valor explícito, inclusive 0,
//     = modo ligador-relocador (saída absoluta, sem M).
//
// Saída: um único ParsedObject (H/T/M/E) ou diagnósticos. Nunca devolve um
// objeto parcial: se houver qualquer diagnóstico, `object` fica vazio.
LinkPassTwoResult runLinkPassTwo(const std::vector<LinkModule>& modules,
                                const LinkPlan& plan,
                                std::optional<std::uint32_t> loadAddress);
