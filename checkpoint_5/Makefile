# Checkpoint 5 - Ligador SIC/XE (Parte 6).
CXX ?= g++
CXXFLAGS ?= -O2
REQUIRED_FLAGS := -std=c++17 -Wall -Wextra -Wpedantic
DEPFLAGS := -MMD -MP
.DEFAULT_GOAL := all

CPPFLAGS += -Iinclude
EXEEXT := $(if $(filter Windows_NT,$(OS)),.exe,)
TARGET := linker$(EXEEXT)
TEST_BIN := build/test_linker$(EXEEXT)

# O parser do ligador reutiliza a copia local do parser legado.
LINK_PARSER ?= LinkerObjectParser
MODULES := ObjectParser $(LINK_PARSER) LinkerPassOne LinkerPassTwo LinkerPipeline
LOCAL_SRC := $(addprefix src/,$(addsuffix .cpp,$(MODULES)))
REQUIRED_FILES := include/LinkerTypes.h \
    $(addprefix include/,$(addsuffix .h,$(MODULES))) $(LOCAL_SRC) \
    include/LoaderTypes.h main.cpp

OBJECTS := build/main.o $(patsubst %.cpp,build/%.o,$(LOCAL_SRC))
LIB_OBJ := $(filter-out build/main.o,$(OBJECTS))
TEST_SRC := tests/test_linker.cpp
TEST_OBJ := build/tests/test_linker.o

.PHONY: all status check-integration check-tests test clean
all: check-integration
	+$(MAKE) --no-print-directory $(TARGET)

status:
	@for f in $(REQUIRED_FILES) $(TEST_SRC); do \
	    if [ -f "$$f" ]; then printf 'OK       %s\n' "$$f"; \
	    else printf 'PENDENTE %s\n' "$$f"; fi; \
	done

check-integration:
	@missing=0; for f in $(REQUIRED_FILES); do \
	    if [ ! -f "$$f" ]; then echo "PENDENTE: $$f" >&2; missing=1; fi; \
	done; \
	if [ $$missing -ne 0 ]; then \
	    echo 'ERRO: faltam modulos do ligador. Consulte make status.' >&2; exit 1; \
	fi

check-tests: check-integration
	@test -f $(TEST_SRC) || { echo 'PENDENTE: suite da Parte 7.' >&2; exit 1; }

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $(REQUIRED_FLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(REQUIRED_FLAGS) $(DEPFLAGS) -c $< -o $@

$(TEST_BIN): $(LIB_OBJ) $(TEST_OBJ)
	$(CXX) $(CXXFLAGS) $(REQUIRED_FLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

# Compilacao e execucao da suite de testes.
test: check-tests
	+$(MAKE) --no-print-directory $(TARGET) $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -rf build linker linker.exe

-include $(OBJECTS:.o=.d) $(TEST_OBJ:.o=.d)
