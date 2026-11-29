# Checkpoint 4 — Carregador SIC/XE

**Linguagem:** C++17

## Visão geral

Neste checkpoint, o projeto incorpora um **carregador absoluto e relocador** ao simulador SIC/XE desenvolvido no Checkpoint 1. O carregador recebe um programa objeto (`.obj`), como os produzidos pelo montador do Checkpoint 2 ou pelo macro-montador do Checkpoint 3, e prepara suas instruções e seus dados na memória da máquina simulada.

O programa pode ser carregado no endereço original definido no objeto (carga absoluta) ou em outro endereço escolhido pelo usuário (carga relocada). Neste segundo caso, são ajustados tanto os endereços de carga dos blocos quanto os valores dos campos indicados pelos registros de modificação.

O objetivo é separar a leitura do objeto, o planejamento, a relocação e a escrita na memória, reutilizando as interfaces do simulador. A CLI apresenta o resultado da carga e o estado final do contador de programa (PC), sem iniciar a execução das instruções.

A interface descrita neste documento carrega um programa objeto por execução. A ligação de múltiplos módulos e a resolução de símbolos externos não fazem parte desse fluxo.

## Fluxo de funcionamento

```text
Programa objeto (.obj)
         |
         v
CLI (main.cpp) — recebe o arquivo e a base opcional
         |
         v
ObjectLoader — coordena as etapas de carga
         |
         v
ObjectParser — interpreta os registros H, T, M e E
         |
         v
LoadPlanner — calcula o delta e valida os endereços
         |
         v
Relocator — ajusta os campos M em memória temporária
         |
         v
Machine (Checkpoint 1) — grava os bytes e ajusta o PC
         |
         v
Resumo da carga — base, bytes, entrada e PC final
```

A fachada `loadObject`, definida em `ObjectLoader`, coordena esse fluxo. Os dados passam por três representações principais:

- `ParsedObject`: registros interpretados, ainda com os endereços originais do arquivo;
- `ValidatedLoadPlan`: plano validado, com endereços originais e finais, delta com sinal e campos a modificar;
- `LoadWritePlan`: blocos finais de bytes prontos para escrita e endereço de execução, quando informado.

A memória da máquina só recebe os blocos após a validação e a relocação. O PC é atualizado depois das escritas bem-sucedidas, se o registro E informar uma entrada. A integração também mantém cópias dos blocos anteriores para restaurá-los caso ocorra uma falha durante a aplicação do plano.

## Organização do código

| Arquivo ou módulo | Função no sistema |
|---|---|
| `include/LoaderTypes.h` | Tipos e contratos compartilhados: registros, diagnósticos, planos e resultados das etapas. |
| `include/ObjectParser.h` e `src/ObjectParser.cpp` | Leitura do arquivo ou texto em memória e interpretação dos registros do programa objeto. |
| `include/LoadPlanner.h` e `src/LoadPlanner.cpp` | Cálculo do delta, mapeamento dos endereços e validação de faixas, sobreposições e entrada. |
| `include/Relocator.h` e `src/Relocator.cpp` | Ajuste dos valores dos campos marcados por M, preservando os demais bytes e as flags da instrução. |
| `include/ObjectLoader.h` e `src/ObjectLoader.cpp` | Integração das etapas, escrita na memória do simulador e atualização do PC. |
| `main.cpp` | Interface de linha de comando (CLI), validação de argumentos, diagnósticos e resumo da carga. |
| `Makefile` | Compilação em C++17, verificação de dependências, testes e limpeza. |
| `tests/test_object_loader.cpp` | Suíte automatizada de testes dos módulos e da integração com o simulador. |
| `examples/` | Programas objeto para demonstração e validação de casos de erro. |

O build reutiliza o núcleo do simulador em `../checkpoint_1/structures/`, incluindo CPU, Loader, Machine, Memory e Registers. A interface de terminal do simulador e os módulos de macros não integram o executável do carregador.

## Formato do programa objeto

O parser utiliza registros de largura fixa, sem separadores entre os campos. Os valores numéricos são representados em hexadecimal.

| Registro | Campos após a letra inicial | Função |
|---|---|---|
| `H` (Header) | Nome (6 caracteres), origem (6 dígitos), tamanho (6 dígitos) | Identifica o programa e a extensão total da área que ele ocupa. |
| `T` (Text) | Endereço (6 dígitos), quantidade de bytes (2 dígitos), dados (2 dígitos por byte) | Contém os bytes de instruções e dados a carregar; de 1 a 30 bytes por registro. |
| `M` (Modification) | Endereço (6 dígitos), largura do campo (2 dígitos) | Indica um campo cujo valor deve receber o delta de relocação. A largura é medida em meios bytes. |
| `E` (End) | Endereço de entrada opcional (6 dígitos) | Finaliza o objeto e, quando informado, determina o endereço inicial de execução. |

A ordem dos registros é H, seguido dos registros T, dos registros M (quando necessários) e de E. O parser aceita linhas vazias e finais de linha LF ou CRLF. Registros desconhecidos, formatos inválidos ou registros fora da ordem são diagnosticados.

## Carga absoluta e relocação

A base de carga é a origem declarada em H, a menos que seja informada uma base explícita. O planejador calcula um deslocamento com sinal:

```text
delta = base de carga - endereço original do registro H
endereço final = endereço original + delta
```

Na carga absoluta, o delta é zero. Na carga relocada, ele pode ser positivo (base maior que a origem) ou negativo (base menor).

O planejamento valida a extensão completa declarada em H e os endereços dos registros T, M e E. As faixas devem respeitar os limites dos campos de endereço do objeto (seis dígitos hexadecimais) e da memória disponível na máquina de destino. A CLI instancia uma memória de 1 MiB, cujo intervalo vai de `0x000000` a `0x0FFFFF`.

Os blocos T não podem se sobrepor nem ultrapassar a faixa do programa. As lacunas entre blocos não recebem escrita. O endereço de entrada, se presente, também é ajustado pelo delta.

O relocador trabalha sobre uma cópia temporária dos bytes. Somente os campos indicados por M são modificados; cada campo recebe o delta calculado pelo planejador. A implementação aceita larguras de 1 a 8 meios bytes e preserva a metade alta do primeiro byte quando a largura é ímpar. Isso mantém as flags das instruções de formato 4 intactas.

Um campo M pode atravessar dois registros T contíguos, mas não pode apontar para bytes ausentes em uma lacuna. Se o valor ajustado ficar negativo ou ultrapassar a capacidade do campo, a carga é rejeitada, sem truncamento ou retorno circular do valor (*wrap-around*).

## Compilação e execução

**Pré-requisitos:** `g++` com suporte a C++17, GNU Make e utilitários de terminal como `grep` e `mkdir`. Em Windows, utilizar um ambiente MSYS2, por exemplo UCRT64. Não são necessárias bibliotecas externas adicionais para compilar o carregador.

Na raiz do repositório, execute:

```bash
cd checkpoint_4
make clean
make status
make
make test
```

O comando `make` gera o executável `object_loader` (`object_loader.exe` no Windows). Os arquivos intermediários de compilação e os resultados dos testes básicos ficam em `build/`.

O comando `make status` verifica os arquivos necessários ao build. Com o módulo `Relocator` disponível, o modo informado é `external`. O build também prevê uma implementação alternativa integrada à fachada (`fallback`) para desenvolvimento independente.

A sintaxe de uso é:

```text
./object_loader programa.obj [--load-address HEX]
```

- **`programa.obj`**: caminho do arquivo objeto a carregar;
- **`--load-address HEX`**: base de carga opcional, em hexadecimal, com ou sem prefixo `0x`;
- **`--help`** ou **`-h`**: exibe as instruções de uso.

Os exemplos a seguir devem ser executados dentro de `checkpoint_4`. No Windows/MSYS2, utilize `./object_loader.exe` no lugar de `./object_loader`.

## Exemplo de carregamento

O arquivo `examples/valid.obj` permite comparar a carga absoluta e a relocação de um mesmo programa objeto.

Para visualizar o conteúdo:

```bash
cat examples/valid.obj
```

```text
HPROG  001000000035
T0010001EB410B40001000519000A0F201A02201453A01B57A0144B10101D3F2FFDAC
T00101E090490404F00000003E8
T00102E07454F46F100002A
M00101705
E001000
```

O registro H identifica o programa `PROG`, com origem `0x001000` e tamanho total `0x35` (53 bytes). Os três registros T contêm 46 bytes efetivamente carregados; os 7 bytes restantes correspondem à lacuna entre os blocos. O registro M indica um campo de cinco meios bytes e o registro E define a entrada em `0x001000`.

### Carga no endereço original

```bash
./object_loader examples/valid.obj
```

Saída esperada:

```text
Programa carregado com sucesso.
Base de carga: 0x001000
Bytes carregados: 46
Endereco de entrada: 0x001000
PC final: 0x001000
```

### Carga em outro endereço

```bash
./object_loader examples/valid.obj --load-address 2000
```

Saída esperada:

```text
Programa carregado com sucesso.
Base de carga: 0x002000
Bytes carregados: 46
Endereco de entrada: 0x002000
PC final: 0x002000
```

Neste caso, a origem passa de `0x001000` para `0x002000`, com delta de `+0x1000`. O número de bytes carregados permanece o mesmo.

Também é possível carregar o programa em uma base menor:

```bash
./object_loader examples/valid.obj --load-address 0500
```

| Informação | Carga absoluta | Relocação positiva | Relocação negativa |
|---|---|---|---|
| Base de carga | `0x001000` | `0x002000` | `0x000500` |
| Delta | `0` | `+0x1000` | `-0x0B00` |
| Bytes carregados | 46 | 46 | 46 |
| Endereço de entrada e PC | `0x001000` | `0x002000` | `0x000500` |

### Verificação dos bytes relocados

O registro `M00101705` aponta para o campo de endereço de uma instrução de formato 4, localizada originalmente em `0x001016`. Os bytes esperados após a carga são:

| Base de carga | Posição da instrução | Bytes em memória | Valor do campo |
|---|---|---|---|
| `0x001000` | `0x001016` | `4B 10 10 1D` | `0x0101D` |
| `0x002000` | `0x002016` | `4B 10 20 1D` | `0x0201D` |
| `0x000500` | `0x000516` | `4B 10 05 1D` | `0x0051D` |

A metade alta do segundo byte (`1`, que representa as flags da instrução nesse exemplo) permanece intacta. Os dados e instruções sem registros M também preservam seus bytes originais. Essas verificações são realizadas diretamente na memória do simulador pela suíte automatizada; a CLI apresenta apenas o resumo da carga.

## Testes e tratamento de erros

### Testes automatizados

```bash
make test
```

Esse comando executa os testes básicos de integração da CLI (*smoke tests*) e compila e executa a suíte `tests/test_object_loader.cpp`. A suíte é vinculada aos módulos do carregador e ao núcleo do simulador sem incluir o `main.cpp` da CLI.

Para executar somente os testes básicos:

```bash
make smoke
```

Os smoke tests verificam as saídas da carga padrão e explícita, o endereço de entrada, os bytes carregados, o PC e os códigos de retorno para objeto e argumentos inválidos. O objeto mínimo e os logs usados nessas verificações são gerados em `build/smoke/`.

A suíte C++ cobre os seguintes cenários:

| Testes | Cenários verificados |
|---|---|
| T01–T03 | Parsing completo, finais de linha CRLF, linhas vazias, E sem entrada, erros de sintaxe, ordem e arquivo ausente. |
| T04–T06 | Planejamento absoluto, delta positivo e negativo, sobreposição e limites de H, memória e campos de endereço. |
| T07–T08 | Carga absoluta e relocada, posição dos blocos, preservação das lacunas, bytes sem M e delta negativo. |
| T09–T11 | Relocação de formato 4, preservação das flags, campo de seis meios bytes, M cruzando registros T contíguos e E sem endereço. |
| T12 | Preservação da memória e do PC após erros de parsing, planejamento, relocação, estouro de campos e limites de memória. |

Com todos os testes aprovados, a saída inclui:

```text
Smoke tests: base padrao, base explicita, PC e codigos de saida: OK
```

E, ao final da suíte:

```text
SUCESSO: Todos os 12 testes foram aprovados!
```

A comparação dos bytes na memória é feita por meio da API pública da `Machine`. A suíte também verifica que o carregamento não inicia a execução de instruções e que, quando E não informa um endereço, o PC anterior é preservado.

### Testes manuais de erro

O diretório `examples/` contém objetos para verificar diferentes falhas do carregador:

| Arquivo | Erro esperado |
|---|---|
| `error_syntax.obj` | Registros inválidos, desconhecidos ou fora da ordem. |
| `error_overlap.obj` | Sobreposição entre blocos T. |
| `error_bounds.obj` | Bloco T e endereço de entrada fora da faixa declarada em H. |
| `error_gap_modification.obj` | Registro M apontando para uma lacuna sem bytes carregados. |

Execute, por exemplo:

```bash
./object_loader examples/error_overlap.obj
echo $?
```

A saída informa o arquivo, a linha e o motivo da rejeição. O código de retorno deve ser `1`.

Os demais casos podem ser reproduzidos com:

```bash
./object_loader examples/error_syntax.obj
./object_loader examples/error_bounds.obj
./object_loader examples/error_gap_modification.obj
```

Para testar uma base que ultrapassa a memória disponível, considerando a extensão do programa:

```bash
./object_loader examples/valid.obj --load-address FFFFF
echo $?
```

O carregamento deve falhar com diagnóstico de limite da memória e retorno `1`.

Para verificar argumentos inválidos:

```bash
./object_loader examples/valid.obj --load-address ZZ
echo $?
```

Como `ZZ` não é um endereço hexadecimal, a CLI apresenta a sintaxe de uso e retorna `2` antes de iniciar a carga.

A CLI utiliza os seguintes códigos de retorno:

| Código | Significado |
|---|---|
| `0` | Carga concluída com sucesso ou solicitação de ajuda. |
| `1` | Falha de leitura, planejamento, relocação, escrita ou outra falha de carregamento. |
| `2` | Argumentos da linha de comando ausentes ou inválidos. |

Em Bash/MSYS2, `echo $?` exibe o código de retorno do último comando executado; deve ser utilizado imediatamente após o comando que se deseja verificar. Os diagnósticos apresentam o motivo da falha e, quando disponível, o arquivo, a linha ou o endereço relacionado ao problema.

## Comandos disponíveis no Makefile

| Comando | Finalidade |
|---|---|
| `make` | Compilar o carregador e gerar o executável. |
| `make test` | Executar os smoke tests e a suíte C++ de testes do carregador. |
| `make smoke` | Executar somente os testes básicos de integração da CLI. |
| `make status` | Conferir dependências e o modo de relocação utilizado. |
| `make clean` | Remover os executáveis e os arquivos gerados em `build/`. |
