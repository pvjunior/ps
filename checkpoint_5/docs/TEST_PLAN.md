# Plano de Testes — Checkpoint 5 (Integrante 7)

## 1. Estratégia e escopo

A suíte em [`tests/test_linker.cpp`](../tests/test_linker.cpp) utiliza exclusivamente **C++17 padrão** e **`assert`**, consumindo apenas as APIs públicas definidas em `checkpoint_5/include/` e `checkpoint_4/include/`:

- `LinkerTypes.h`
- `LinkerObjectParser.h`
- `LinkerPassOne.h`
- `LinkerPassTwo.h`
- `LinkerPipeline.h`
- `LoaderTypes.h` / `ObjectParser.h`

Nenhum arquivo das Partes 1 a 6 foi alterado. A compilação e execução completas ocorrem via `make test` dentro de `checkpoint_5/`.

---

## 2. Exemplos reproduzíveis em `checkpoint_5/examples/`

| Arquivo | Objetivo |
|---|---|
| [`examples/ref_a.obj`](../examples/ref_a.obj) | Módulo A do caso de referência (`H 001000..000010`, `R EXT`, `T 001000: 4B100003`, `M00100105+EXT`, `E001000`). |
| [`examples/ref_b.obj`](../examples/ref_b.obj) | Módulo B do caso de referência (`H 002000..000010`, `D EXT=002004`, `T 002004: 4F0000`, `E` vazio). |
| [`examples/abs_cancel_a.obj`](../examples/abs_cancel_a.obj) | Módulo com uso de símbolo absoluto (`+KABS`) e cancelamento de termos relativos no mesmo campo (`+SYM2 - SYM1`). |
| [`examples/abs_cancel_b.obj`](../examples/abs_cancel_b.obj) | Módulo definindo símbolo absoluto (`KABS=000123A`) e dois símbolos relativos (`SYM1=002002`, `SYM2=00200A`). |
| [`examples/error_syntax.obj`](../examples/error_syntax.obj) | Entradas malformadas para testar localização de diagnósticos (`D` com hex inválido, `T` com contagem divergente, `R` após `T`, `M` inválido). |
| [`examples/error_undef.obj`](../examples/error_undef.obj) | Módulo declarando `R MISS` e utilizando `+MISS` sem definição em nenhum módulo. |
| `../checkpoint_2/examples/valid.obj` | Objeto legado real gerado pelo montador do Checkpoint 2 (`H/T/M/E`). |

---

## 3. Casos de teste registrados

| ID | Requisito | Entrada | Resultado esperado | Diagnóstico esperado | Módulo responsável |
|---|---|---|---|---|---|
| `T01` | 1. Leitura (legado) | `../checkpoint_2/examples/valid.obj` | `header` `PROG` (`001000..000035`), 3 `T`, 1 `M` local sem termo externo, `E=001000` | Nenhum | `LinkerObjectParser` / `ObjectParser` |
| `T02` | 1. Leitura (estendido) | `ref_a.obj`, `ref_b.obj`, `abs_cancel_a.obj`, `abs_cancel_b.obj` | `D` relativo e absoluto, múltiplos símbolos em `D`/`R`, `M` com `+` e `-` | Nenhum | `LinkerObjectParser` |
| `T03` | 1. Leitura (erros) | `examples/error_syntax.obj` e caminho ausente | `success() == false`, arquivo e linha exatos (`2`, `3`, `4`, `5`) em cada erro | `invalid D record`, `invalid T record`, `D and R records must precede T and M`, `invalid M record`, `could not open object file` | `LinkerObjectParser` |
| `T04` | 2. 1ª Passagem (TSE) | `ref_a + ref_b` e `abs_cancel_a + abs_cancel_b` | Offsets `000000` e `000010`, `totalLength=000020`, `EXT=000014` (rel), `KABS=000123` (abs), `SYM1=000012`, `SYM2=00001A` | Nenhum | `LinkerPassOne` |
| `T05` | 2. 1ª Passagem (`E`) | Primeiro módulo com `E` vazio + segundo com `E002004`; depois primeiro com `E001004` | `entryImageOffset == nullopt` quando o 1º `E` é vazio; `000004` quando o 1º informa `E001004` | Nenhum | `LinkerPassOne` |
| `T06` | 2. 1ª Passagem (erros) | Símbolo duplicado (`SYM`), `D`/`T`/`E` fora de `H`, `T` sobreposto e soma `> FFFFFF` | `success() == false` em todos os cenários | `duplicate external symbol in TSE`, `relative D symbol lies outside`, `T record overlaps`, `T record lies outside`, `E record address lies outside`, `linked image length exceeds` | `LinkerPassOne` |
| `T07` | 3. 2ª Passagem (cálculo) | `valid.obj` (delta `-0x1000`) e `abs_cancel_a + abs_cancel_b` | `4B10101D -> 4B10001D` com `M00001705`; `KABS=000123` e `+SYM2-SYM1=00000D` com `baseCoeff=0` (sem `M` nos 2 modos) | Nenhum | `LinkerPassTwo` |
| `T08` | 3. 2ª Passagem (erros) | `error_undef.obj`, `M` sem `R`, `+EXT + EXT` (`coeff=2`) e `-EXT` (`coeff=-1`) nos 2 modos | Rejeita todos os casos em modo ligador e ligador-relocador | `undefined external symbol`, `not declared in R record`, `invalid relocation base coefficient` | `LinkerPassTwo` |
| `T09` | 4. Campos (válidos) | `4B 90 00 03` (`M` width `05` cruzando 2 `T` contíguos) + campo par `06` + bytes sem `M` | `4B 90 30 17` (nibble `9` preservado), `AA BB` intactos e `00 30 24` na base `003000` | Nenhum | `LinkerPassTwo` |
| `T10` | 4. Campos (erros) | Largura `07`, estouro `FFFF0 + 2000`, sobreposição parcial e `M` sobre lacuna | `success() == false` para cada erro de campo | `between 1 and 6 half-bytes`, `does not fit in the M record width`, `partially overlap`, `not fully covered by T records` | `LinkerPassTwo` |
| `T11` | 5. Caso de referência | `ref_a.obj + ref_b.obj` via `runLinker` (`nullopt`, `003000`, `000800`, `000000`) | Registros `H/T/M/E` idênticos à tabela de referência; base explícita `0` não emite `M` | Nenhum | `LinkerPipeline` |
| `T12` | 5. Consumidor de referência | Saída relocável de `T11` carregada pelo consumidor nas bases `3000`, `0800` e `0` | Imagem de memória e entrada `E` idênticas às saídas absolutas do ligador-relocador | Nenhum | `LinkerPipeline` + `ObjectParser` (CP4) |
| `T13` | 5. Integração legado | `../checkpoint_2/examples/valid.obj` via `runLinker` nos 2 modos + consumidor | Blocos `T <= 30` bytes, lacuna preservada e equivalência na base `002500` | Nenhum | `LinkerPipeline` |
| `T14` | 5. Preservação na fachada | Falhas (`error_undef`, `error_syntax`), `output == input` e erro de I/O após saída válida | Saída válida anterior e arquivo de entrada preservados byte a byte | `overwrite` no caso de sobrescrita | `LinkerPipeline` |
| `T15` | 5. CLI (`./linker`) | Execuções de `./linker` com `--help`, sem base, `--load-address 3000/0`, erro de ligação, erro de I/O e uso inválido (`ZZ`, `1000000`, repetido) | Códigos `0`, `1` e `2` corretos; saída anterior preservada após falha | Diagnósticos em `stderr` | `main.cpp` |

---

## 4. Detalhamento dos campos de relocação (antes e depois)

| Cenário | Endereço (na imagem / final) | Largura (meios bytes) | Bytes antes | Bytes depois | `M` residual |
|---|---|---|---|---|---|
| `ref_a + ref_b` (Ligador, base omitida) | `000001` | `05` | `4B 10 00 03` | `4B 10 00 17` | `M00000105` |
| `ref_a + ref_b` (Ligador-relocador `003000`) | `003001` | `05` | `4B 10 00 03` | `4B 10 30 17` | Nenhum |
| `ref_a + ref_b` (Ligador-relocador `000800`) | `000801` | `05` | `4B 10 00 03` | `4B 10 08 17` | Nenhum |
| `ref_a + ref_b` (Ligador-relocador `000000`) | `000001` | `05` | `4B 10 00 03` | `4B 10 00 17` | Nenhum |
| `valid.obj` legado (Ligador, delta `-0x1000`) | `000017` | `05` | `4B 10 10 1D` | `4B 10 00 1D` | `M00001705` |
| `abs_cancel` — absoluto `KABS` (ambos modos) | `000000` / `003000` | `06` | `00 00 00` | `00 01 23` | Nenhum (`coeff=0`) |
| `abs_cancel` — cancelamento `+SYM2 - SYM1` (ambos modos) | `000003` / `003003` | `06` | `00 00 05` | `00 00 0D` | Nenhum (`coeff=0`) |
| `T09` — formato 4 (`xbpe=9`) cruzando 2 `T` (`003000`) | `003001` | `05` | `4B 90 00 03` | `4B 90 30 17` | Nenhum |
| `T09` — largura par (`06`) após bytes sem `M` (`003000`) | `003006` | `06` | `AA BB 00 00 10` | `AA BB 00 30 24` | Nenhum |

---

## 5. Matriz de cobertura (`README_07_testes_exemplos.md`)

| Seção da cobertura mínima | Casos que validam |
|---|---|
| 1. Leitura (`H/T/M/E` legado, `D/R/M` estendido, erros e localização) | `T01`, `T02`, `T03` |
| 2. Primeira passagem (posicionamento, lacunas, TSE rel/abs, `E` e erros) | `T04`, `T05`, `T06` |
| 3. Segunda passagem (`M` adiante, delta negativo, `+/-`, `coeff 0/1`, erros) | `T07`, `T08` |
| 4. Campos de modificação (formato 4, par, `T` contíguos, largura/estouro/sobreposição/lacuna) | `T09`, `T10` |
| 5. Integração (caso de referência, consumidor nas bases `3000`/`0800`/`0`, legado, CLI `0/1/2` e preservação) | `T11`, `T12`, `T13`, `T14`, `T15` |
