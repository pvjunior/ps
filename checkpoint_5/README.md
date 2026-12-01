# Checkpoint 5 — Ligador e ligador-relocador SIC/XE

**Linguagem:** C++17

## Visão geral

O Checkpoint 5 acrescenta ao projeto um ligador em duas passagens. A entrada é uma lista ordenada de programas objeto e a saída é um único programa objeto, compatível com o formato H/T/M/E utilizado pelo carregador do Checkpoint 4. O objetivo é resolver referências entre módulos, posicionar suas seções e ajustar os campos de endereço.

Há dois modos de funcionamento:

- **Ligador:** resolve a ligação entre módulos com origem zero e mantém registros M locais para os campos que ainda precisam receber a base durante a carga relocadora.
- **Ligador-relocador:** recebe a base de carga antecipadamente, resolve a ligação e aplica a relocação completa, gerando um objeto absoluto sem registros M pendentes.

A ligação não escreve diretamente na memória do simulador, não inicializa o PC e não executa instruções. Essas responsabilidades permanecem nas etapas de carga e simulação.

**Estado da integração:** este documento descreve o contrato do checkpoint. A disponibilidade do executável completo depende da publicação e integração dos módulos das sete partes. Use `make status` para conferir os arquivos e `make test` para executar a suíte quando estiver disponível. A existência dos arquivos não substitui a validação por compilação e testes. A fachada também possui uma implementação provisória das passagens para desenvolvimento independente; ela não substitui os módulos definitivos nem a suíte de testes.

## Fluxo de funcionamento

```text
Módulos objeto (.obj), na ordem da CLI
                 |
                 v
main.cpp — argumentos, saída e base opcional
                 |
                 v
LinkerPipeline — coordenação
                 |
                 v
Parser do ligador — leitura e diagnósticos
                 |
                 v
LinkerPassOne — posicionamento e TSE completa
                 |
                 v
LinkerPassTwo — resolução dos usos e ajustes de M
                 |
                 v
LinkerPipeline — serialização H/T/M/E
                 |
                 v
Objeto ligado (.obj) + resumo no terminal
                 |
       +---------+---------+
       |                   |
Carregador relocador  Carregador absoluto
(base na carga)       (base já aplicada)
```

A fachada `runLinker` recebe os caminhos de entrada, o caminho de saída e a base opcional. Só prossegue para a primeira passagem após leitura bem-sucedida de todos os módulos e para a segunda após obter um plano válido. Diagnósticos são propagados à CLI; em caso de erro, o resultado não deve substituir um objeto válido anterior.

## Organização do código

| Parte | Arquivos / diretórios | Responsabilidade |
|---|---|---|
| 1 | `include/LinkerTypes.h` | Contratos, módulos, plano, modificações e resultados compartilhados. |
| 2 | `include/LinkerObjectParser.h`, `src/LinkerObjectParser.cpp` | Leitura de objetos legados e registros estendidos, preservando localização. |
| 3 | `include/LinkerPassOne.h`, `src/LinkerPassOne.cpp` | Posicionamento dos módulos e construção da TSE. |
| 4 | `include/LinkerPassTwo.h`, `src/LinkerPassTwo.cpp` | Resolução de referências externas, modificações locais e relocação. |
| 5 | `include/LinkerPipeline.h`, `src/LinkerPipeline.cpp` | Fachada, integração e publicação segura do objeto. |
| 6 | `main.cpp`, `Makefile`, `README.md` | Interface de terminal, build e documentação geral. |
| 7 | `tests/test_linker.cpp`, `examples/`, `docs/TEST_PLAN.md` | Exemplos, testes isolados e de integração. |

O build compila `../checkpoint_4/src/ObjectParser.cpp` uma única vez, junto com o novo `LinkerObjectParser.cpp`, sem incorporar o `main.cpp` do carregador nem os módulos do simulador. Os cabeçalhos legados `LoaderTypes.h` e `ObjectParser.h` presentes em `include/` são cópias dos cabeçalhos públicos do CP4; devem permanecer compatíveis com os originais. O diretório local de cabeçalhos tem prioridade para evitar declarações duplicadas. A cópia local de `src/ObjectParser.cpp` não é compilada.

## Registros do programa objeto

Os campos numéricos são representados em hexadecimal. Os registros H/T/M/E legados seguem o formato de largura fixa do CP2/CP4. Os registros D/R e o termo externo em M seguem o contrato do parser do ligador (Parte 2).

| Registro | Função |
|---|---|
| `H` (Header) | Nome da seção (6 caracteres), origem (6 dígitos) e comprimento (6 dígitos). |
| `T` (Text) | Endereço (6 dígitos), número de bytes (2 dígitos) e bytes em hexadecimal. A saída contém até 30 bytes por registro. |
| `D` (Define) | Definições de símbolos externos, relativos ou absolutos. |
| `R` (Refer) | Declaração dos símbolos externos utilizados pelo módulo. |
| `M` (Modification) | Endereço (6 dígitos), largura (2 dígitos, de 1 a 6 meios bytes), e, na entrada estendida, termo externo opcional com sinal e nome. Sem termo, representa ajuste local. |
| `E` (End) | Fim do módulo e endereço de entrada opcional (6 dígitos). |

Na sintaxe do parser do ligador, D contém pares de nome de seis caracteres e valor hexadecimal de seis dígitos. Uma definição absoluta usa um único par seguido de `A` (por exemplo, `DABS   000123A`). R contém nomes de seis caracteres, preenchidos à direita com espaços. Um M externo acrescenta o sinal `+` ou `-` e o nome de seis caracteres ao M local (por exemplo, `M00100105+EXT   `). D e R precedem os registros T e M.

D e R são resolvidos durante a ligação e não são emitidos no objeto final. A saída utiliza somente H/T/M/E; no modo absoluto, a lista M fica vazia.

## Primeira passagem — Tabela de Símbolos Externos (TSE)

A primeira passagem posiciona as seções na ordem de entrada e reserva o comprimento declarado em H, inclusive as lacunas sem texto. O primeiro módulo inicia no deslocamento zero. Cada seção seguinte começa ao fim da extensão reservada pela anterior.

A TSE reúne nomes de seções e símbolos definidos pelos módulos. Símbolos relativos são convertidos em deslocamentos na imagem; símbolos absolutos preservam o valor original. Nomes duplicados, sobreposições de textos, definições e entradas fora das faixas e estouro do comprimento devem ser rejeitados.

Para origem original `O`, início do módulo na imagem `S` e endereço original `P`, o deslocamento correspondente é `S + (P - O)`. Com base `B`, o endereço final é `B + S + (P - O)`. Os cálculos intermediários usam aritmética com sinal para validar limites antes da conversão.

A entrada do objeto final vem do E do primeiro módulo. Se não houver endereço nele, a entrada do resultado permanece ausente, mesmo que os módulos posteriores possuam entrada.

## Segunda passagem — ligação e relocação

A segunda passagem utiliza a TSE completa para resolver referências externas, inclusive as definidas em módulos posteriores. Os blocos de texto são mapeados na imagem, preservando lacunas.

Para cada campo marcado por M, considera-se o valor inicial e um coeficiente de base inicialmente zero:

- M local: soma `S - O` ao valor e 1 ao coeficiente.
- M externo: soma ou subtrai o valor do símbolo conforme o sinal; se relativo, ajusta também o coeficiente pelo sinal. Símbolo absoluto não altera o coeficiente.
- Modificações do mesmo campo são acumuladas antes da validação final. O coeficiente deve ser 0 (fixo) ou 1 (relocável).

No modo ligador, grava-se o valor acumulado e mantém-se um M local por campo com coeficiente 1. No modo ligador-relocador, grava-se o valor acumulado mais `B × coeficiente` e não se emitem M residuais.

A largura do campo é medida em meios bytes (nibbles). Para largura ímpar, começa-se no nibble baixo do primeiro byte, preservando o nibble alto (por exemplo, flags de uma instrução de formato 4). Campos podem atravessar registros T contíguos do mesmo módulo, mas não lacunas. Sobreposições parciais, símbolos não declarados/indefinidos, coeficientes inválidos e valores que não caibam na largura são erros.

Os campos de seis dígitos suportam valores até `FFFFFF`; o fim exclusivo de uma faixa pode chegar a `1000000`. A faixa efetiva de memória do simulador é validada pelo carregador correspondente.

## Geração do objeto e compatibilidade com o carregador

O H final contém o nome do primeiro módulo, origem (zero ou base explícita) e comprimento total. Os registros T são divididos em blocos de até 30 bytes, sem preenchimento de lacunas. E preserva a ausência ou presença de entrada; quando presente, usa a coordenada correspondente ao modo escolhido.

A fachada deve impedir que a saída sobrescreva uma entrada e usar um arquivo temporário antes de publicar o objeto. Uma falha de leitura, ligação ou gravação não deve destruir uma saída válida anterior.

| Modo | Origem H | Endereços T/E | M residuais | Destino |
|---|---|---|---|---|
| Ligador (base omitida) | `000000` | Deslocamentos | Campos com coeficiente 1 | Carregador relocador |
| Ligador-relocador (base explícita) | Base informada | Endereços finais | Nenhum | Carregador absoluto |

Base explicitamente igual a zero significa modo ligador-relocador, e não modo ligador. `std::optional` permite distinguir as duas situações.

## Compilação e execução

Requisitos: compilador com suporte a C++17 e `std::from_chars` para inteiros, GNU Make e shell compatível com as receitas POSIX. No Windows, recomenda-se o MSYS2 UCRT64 com g++ moderno. GCC 6.3 não atende aos requisitos.

A partir da raiz do repositório:

```bash
cd checkpoint_5
make status
make
make test
```

| Comando | Finalidade |
|---|---|
| `make status` | Lista dependências disponíveis e pendentes. |
| `make` | Compila as fontes e gera `linker` (Linux) ou `linker.exe` (Windows). |
| `make test` | Compila o executável e a suíte da Parte 7, executando a suíte. Se faltar código ou teste, falha explicitamente. |
| `make clean` | Remove `build/` e os executáveis do CP5; não remove fontes ou exemplos. |

O Makefile usa `-std=c++17 -Wall -Wextra -Wpedantic`, guarda objetos e dependências em `build/` e separa o `main.cpp` da CLI do executável de testes. O novo parser é `LinkerObjectParser`. A variável `LINK_PARSER` identifica esse módulo.

### Compilação provisória durante a integração

Enquanto os cabeçalhos das duas passagens ainda não estiverem presentes, a fachada contém uma alternativa de desenvolvimento. Para exercitar a CLI sem alterar o build definitivo, é possível compilar separadamente um executável de demonstração. Em Bash, a partir de `checkpoint_5`:

```bash
mkdir -p build
g++ -std=c++17 -Wall -Wextra -Wpedantic -O2 -Iinclude -I../checkpoint_4/include main.cpp src/LinkerObjectParser.cpp src/LinkerPipeline.cpp ../checkpoint_4/src/ObjectParser.cpp -o build/linker-preview.exe
```

O nome `build/linker-preview.exe` identifica a compilação provisória no Windows/MSYS2 (em Linux pode-se usar o mesmo comando ou omitir `.exe`). Para os exemplos abaixo, substitua `./linker` por `./build/linker-preview.exe` ao usar essa compilação. Este comando aplica-se ao estágio em que ambas as passagens externas estão ausentes; quando forem integradas, utilize `make` e `make test`. O executável provisório não é a entrega final, e a compilação manual não executa a suíte.

### Interface de linha de comando

Sintaxe:

```text
./linker modulo1.obj [modulo2.obj ...] -o saida.obj [--load-address HEX]
```

No Windows, use `./linker.exe` nos comandos. A CLI exige pelo menos uma entrada e uma saída, preserva a ordem dos módulos e aceita a base hexadecimal com ou sem prefixo `0x`, de zero até `FFFFFF`. Caminhos com espaços devem estar entre aspas. Caminhos iniciados por hífen podem ser fornecidos com prefixo `./`.

| Código de saída | Significado |
|---|---|
| `0` | Sucesso (ou exibição de `--help`). |
| `1` | Erro de ligação, gravação ou outra falha de execução. |
| `2` | Argumentos inválidos, opções repetidas, ausentes ou base malformada. |

Diagnósticos da fachada são exibidos em `stderr`, no formato `arquivo:linha: mensagem`. No sucesso, a CLI apresenta modo, quantidade de módulos, origem, comprimento, entrada (se houver) e caminho publicado.

## Demonstração reproduzível dos dois modos

O exemplo abaixo usa somente o formato legado H/T/M/E, para demonstrar a interface sem depender dos nomes dos exemplos da Parte 7. Execute depois de integrar os módulos, a partir de `checkpoint_5`, em Bash (Linux ou MSYS2). Os objetos temporários ficam em `build/demo/`.

```bash
mkdir -p build/demo
printf '%s\n' 'HA     001000000010' 'T001000044B101003' 'M00100105' 'E001000' > build/demo/a.obj
printf '%s\n' 'HB     002000000010' 'T002004034F0000' 'E' > build/demo/b.obj
```

Ligador:

```bash
./linker build/demo/a.obj build/demo/b.obj -o build/demo/ligado.obj
cat build/demo/ligado.obj
```

Ligador-relocador:

```bash
./linker build/demo/a.obj build/demo/b.obj -o build/demo/absoluto.obj --load-address 3000
cat build/demo/absoluto.obj
```

Resultados esperados pelos contratos, também observados com a implementação provisória da fachada. A confirmação com as passagens definitivas depende da integração e da suíte:

| Campo | Ligador | Ligador-relocador |
|---|---|---|
| H (origem / comprimento) | `000000 / 000020` | `003000 / 000020` |
| T do módulo A | `000000: 4B100003` | `003000: 4B103003` |
| T do módulo B | `000014: 4F0000` | `003014: 4F0000` |
| M | `M00000105` | Ausente |
| E | `E000000` | `E003000` |

O M local do primeiro módulo transforma o campo inicial `01003` em `00003` na imagem de origem zero. No modo absoluto, soma-se a base `03000` e obtém-se `03003`. O comprimento inclui as lacunas entre os textos.

Para conferir a distinção entre base omitida e zero explícito:

```bash
./linker build/demo/a.obj build/demo/b.obj -o build/demo/zero.obj --load-address 0
cat build/demo/zero.obj
```

A saída de base zero tem os mesmos endereços e bytes do objeto relocável deste exemplo, mas sem M pendente.

Para conferir o código de uso inválido:

```bash
./linker build/demo/a.obj -o build/demo/erro.obj --load-address ZZ
echo $?
```

O retorno esperado é `2`. Em caso de falha de ligação (por exemplo, entrada inexistente), o retorno esperado é `1`.

## Testes e validação

A suíte detalhada é responsabilidade da Parte 7. Deve cobrir leitura de objetos legados e estendidos, posicionamento e TSE, símbolos absolutos e relativos, usos externos, ajustes locais, preservação de flags, lacunas, limites, códigos da CLI e preservação de saídas anteriores em caso de falha.

O caso de referência da Parte 7 contém dois módulos: A usa EXT em um campo de cinco meios bytes cujo valor inicial é `00003`; B define EXT em `002004` e começa no deslocamento `000010`. EXT resulta no deslocamento `000014`. O objeto relocável contém `4B100017` em `000000` e M em `000001`; com base `003000`, contém `4B103017` em `003000`, sem M. O teste deve comparar a imagem e a entrada após a carga nos dois modos, inclusive em outra base (`000800`).

Os objetos desse caso externo e o plano de testes ficam sob responsabilidade da Parte 7. Para reproduzir a entrada do caso de referência com a sintaxe do parser, os seguintes comandos criam arquivos temporários em Bash:

```bash
mkdir -p build/demo
printf '%s\n' 'HA     001000000010' 'REXT   ' 'T001000044B100003' 'M00100105+EXT   ' 'E001000' > build/demo/ext-a.obj
printf '%s\n' 'HB     002000000010' 'DEXT   002004' 'T002004034F0000' 'E' > build/demo/ext-b.obj
```

O exemplo legado acima complementa a documentação de uso; não substitui a suíte nem comprova sozinho a resolução de símbolos externos.

## Relação com os checkpoints anteriores

- **Checkpoint 1:** simulador e API de escrita na memória.
- **Checkpoint 2:** montador e geração do objeto H/T/M/E.
- **Checkpoint 3:** expansão de macros seguida da montagem.
- **Checkpoint 4:** leitura e carga de objetos, com relocação quando necessária.
- **Checkpoint 5:** ligação de vários módulos e escolha de quando aplicar a base de carga.
