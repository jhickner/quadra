SPARQL_C ?= $(abspath ../sparql-c)
SPARQL_C_REV ?= main
QUADRA_SHACL ?= $(abspath ../quadra-shacl)
QEMBED ?= $(CURDIR)
UNAME := $(shell uname)
RELRO := -Wl,-z,relro,-z,now
PG_INC := $(shell pg_config --includedir)
PG_LIB := $(shell pg_config --libdir)
PG_SHARE := $(shell pg_config --sharedir)
PGVECTOR_REV ?= v0.8.1
EMBED ?= $(if $(EXE),0,1)
EXE := $(if $(filter Windows_NT,$(OS)),.exe,)
WIN_CC ?= zig cc -target x86_64-windows-gnu
WIN_AR ?= zig ar
WIN_PQ ?= $(B)/win/lib

ifeq ($(SAN),1)
B := $(abspath build-san)
OPT := -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
LDOPT := -fsanitize=address,undefined
else
B := $(abspath build)
OPT := -O2 -g -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fPIE
LDOPT := $(if $(filter Linux,$(UNAME)),-pie $(RELRO))
endif

SRC := $(abspath vendor/sparql-c)
SB := $(B)/sparql-c
QS := vendor/quadra-shacl
WARN := -std=c11 -Wall -Wextra -Wpedantic -Werror
DEFS := -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DQUADRA_SHACL $(if $(filter 1,$(EMBED)),-DQUADRA_EMBED)
INC := -Iquadra -I$(B)/gen -I$(SRC)/lib/include -I$(SRC)/core/include -I$(SRC)/dialects/pg -I$(SRC)/mappings/quad -I$(SRC)/mappings/quad/pg \
       -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -I$(QS)/include $(if $(filter 1,$(EMBED)),-I$(QEMBED)/embed)
QSRC := $(wildcard quadra/*.c)
QOBJ := $(QSRC:quadra/%.c=$(B)/obj/quadra/%.o)
WEB := $(wildcard web/*)
EMBED_LIBS := $(if $(filter 1,$(EMBED)),$(shell $(MAKE) -s -C $(QEMBED)/embed ldflags 2>/dev/null))
EMBED_LIB := $(QEMBED)/build/embed/libqembed.a
EMBED_MODEL := $(QEMBED)/build/models/nomic-embed-text.gguf

WB := $(B)/win

.PHONY: all quadra engine pgvector embed vendor vendor-shacl fuzz clean win FORCE

all: quadra engine $(if $(EXE),,pgvector)

quadra: $(B)/bin/quadra

engine: $(B)/bin/onto-engine$(EXE)

win: $(WB)/bin/onto-engine.exe $(WB)/bin/quadra.exe

pgvector: $(PG_SHARE)/extension/vector.control

embed:
	$(MAKE) -C $(QEMBED)/embed lib model

$(PG_SHARE)/extension/vector.control:
	@test -d $(B)/pgvector || git clone -q --depth 1 --branch $(PGVECTOR_REV) https://github.com/pgvector/pgvector.git $(B)/pgvector
	$(MAKE) -C $(B)/pgvector PG_CONFIG=$(shell which pg_config)
	$(MAKE) -C $(B)/pgvector install PG_CONFIG=$(shell which pg_config)

vendor:
	@rev=$$(git -C $(SPARQL_C) rev-parse --short $(SPARQL_C_REV)); \
	rm -rf vendor/sparql-c && mkdir -p vendor/sparql-c && \
	git -C $(SPARQL_C) archive $$rev Makefile lib core dialects mappings | tar -x -C vendor/sparql-c && \
	echo $$rev > vendor/sparql-c/REVISION && echo "vendor/sparql-c at $$rev"

vendor-shacl:
	@rev=$$(git -C $(QUADRA_SHACL) rev-parse --short HEAD); \
	rm -rf $(QS) && mkdir -p $(QS) && git -C $(QUADRA_SHACL) archive $$rev src include | tar -x -C $(QS) && \
	echo $$rev > $(QS)/REVISION && echo "$(QS) at $$rev"

SPARQL_SRCS := $(shell find $(SRC) -type f \( -name '*.c' -o -name '*.h' -o -name '*.sql' -o -name Makefile \))

$(B)/lib/libsparql_pg.a: $(SPARQL_SRCS)
	@$(MAKE) -s -C $(SRC) B=$(SB) OPT="$(OPT)" $(SB)/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	cp $(SB)/lib/libsparql_pg.a $@
	@touch $@

$(B)/bin/embed-assets: quadra/tools/embed.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -o $@ $<

$(B)/gen/assets.c: $(B)/bin/embed-assets $(WEB) onto/schema.sql
	@mkdir -p $(dir $@)
	$(B)/bin/embed-assets $@ schema.sql=onto/schema.sql $(foreach f,$(WEB),$(f)=$(f))

$(B)/gen/embed.flag: FORCE
	@mkdir -p $(dir $@)
	@echo "$(EMBED) $(QEMBED)" | cmp -s - $@ || echo "$(EMBED) $(QEMBED)" > $@

$(B)/obj/quadra/embed.o: $(B)/gen/embed.flag

$(B)/obj/quadra/%.o: quadra/%.c quadra/*.h
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(WARN) $(DEFS) $(INC) -c $< -o $@

$(B)/obj/qshacl.o: $(QS)/src/*.c $(QS)/src/*.h $(QS)/include/*.h
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -std=c11 -Wall -Wextra -Werror -I$(QS)/src $(INC) -c $(QS)/src/qshacl.c -o $@

$(B)/obj/assets.o: $(B)/gen/assets.c quadra/assets.h
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -Iquadra -c $< -o $@

$(EMBED_LIB):
	$(MAKE) -C $(QEMBED)/embed lib

$(EMBED_MODEL):
	$(MAKE) -C $(QEMBED)/embed model

$(B)/bin/quadra: $(QOBJ) $(B)/obj/qshacl.o $(B)/obj/assets.o $(B)/lib/libsparql_pg.a $(if $(filter 1,$(EMBED)),$(EMBED_LIB) $(EMBED_MODEL))
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -o $@ $(QOBJ) $(B)/obj/qshacl.o $(B)/obj/assets.o $(B)/lib/libsparql_pg.a -L$(PG_LIB) -lpq -lm -lpthread $(EMBED_LIBS) $(LDOPT)

$(B)/bin/onto-engine$(EXE): engine/onto-engine.c $(B)/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(B)/lib/libsparql_pg.a -L$(PG_LIB) -lpq -lm

$(WB)/bin/onto-engine.exe: engine/onto-engine.c FORCE
	@mkdir -p $(WB)/tools $(dir $@)
	@printf '#!/bin/sh\nexec $(WIN_AR) "$$@"\n' > $(WB)/tools/ar && chmod +x $(WB)/tools/ar
	PATH="$(WB)/tools:$$PATH" $(MAKE) -C $(SRC) B=$(WB)/sparql-c CC="$(WIN_CC)" $(WB)/sparql-c/lib/libsparql_pg.a
	$(WIN_CC) -O2 -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(WB)/sparql-c/lib/libsparql_pg.a -L$(WIN_PQ) -lpq

FUZZ_CC ?= xcrun clang
FUZZ_CXX ?= xcrun clang++
FB := $(abspath build-fuzz)
FUZZ_LIB := $(filter-out quadra/main.c quadra/api.c quadra/mcp.c,$(QSRC))
FUZZERS := http json yaml sparql nquads
LLVM_TAG := llvmorg-21.1.0
LF_SRC := $(FB)/llvm/compiler-rt/lib/fuzzer
SANCOV := -fsanitize-coverage=inline-8bit-counters,indirect-calls,trace-cmp,pc-table
FSAN := -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer

fuzz: $(FUZZERS:%=$(FB)/bin/fuzz-%)

$(LF_SRC)/FuzzerLoop.cpp:
	rm -rf $(FB)/llvm
	git clone -q --depth 1 --filter=blob:none --sparse --branch $(LLVM_TAG) https://github.com/llvm/llvm-project.git $(FB)/llvm
	git -C $(FB)/llvm sparse-checkout set compiler-rt/lib/fuzzer

$(FB)/libFuzzer.a: $(LF_SRC)/FuzzerLoop.cpp
	@mkdir -p $(FB)/lf
	cd $(FB)/lf && for f in $(LF_SRC)/*.cpp; do $(FUZZ_CXX) -O2 -g -std=c++17 -fno-omit-frame-pointer -c $$f || exit 1; done
	rm -f $@ && ar rcs $@ $(FB)/lf/*.o

$(FB)/sparql-c/lib/libsparql_pg.a: FORCE
	@$(MAKE) -s -C $(SRC) CC="$(FUZZ_CC)" B=$(FB)/sparql-c OPT="-O1 -g $(FSAN) $(SANCOV)" $(FB)/sparql-c/lib/libsparql_pg.a

$(FB)/bin/fuzz-%: quadra/fuzz/fuzz_%.c $(FUZZ_LIB) $(B)/gen/assets.c $(FB)/sparql-c/lib/libsparql_pg.a $(FB)/libFuzzer.a
	@mkdir -p $(dir $@)
	$(FUZZ_CXX) -x c -std=c11 -O1 -g $(FSAN) $(SANCOV) $(WARN) $(filter-out -DQUADRA_EMBED,$(DEFS)) $(INC) -I$(QS)/src -o $@ $< $(FUZZ_LIB) $(QS)/src/qshacl.c $(B)/gen/assets.c \
	  -x none $(FB)/sparql-c/lib/libsparql_pg.a $(FB)/libFuzzer.a -L$(PG_LIB) -lpq -lm -lpthread -lc++

WOBJ := $(QSRC:quadra/%.c=$(WB)/obj/quadra/%.o)

$(WB)/sparql-c/lib/libsparql_pg.a: FORCE
	@mkdir -p $(WB)/tools
	@printf '#!/bin/sh\nexec $(WIN_AR) "$$@"\n' > $(WB)/tools/ar && chmod +x $(WB)/tools/ar
	PATH="$(WB)/tools:$$PATH" $(MAKE) -s -C $(SRC) B=$(WB)/sparql-c CC="$(WIN_CC)" $(WB)/sparql-c/lib/libsparql_pg.a

$(WB)/obj/quadra/%.o: quadra/%.c quadra/*.h
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 $(WARN) -D_POSIX_C_SOURCE=200809L -DQUADRA_SHACL $(INC) -c $< -o $@

$(WB)/obj/qshacl.o: $(QS)/src/*.c $(QS)/src/*.h $(QS)/include/*.h
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -I$(QS)/src $(INC) -c $(QS)/src/qshacl.c -o $@

$(WB)/obj/assets.o: $(B)/gen/assets.c quadra/assets.h
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Iquadra -c $< -o $@

$(WB)/bin/quadra.exe: $(WOBJ) $(WB)/obj/qshacl.o $(WB)/obj/assets.o $(WB)/sparql-c/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -o $@ $(WOBJ) $(WB)/obj/qshacl.o $(WB)/obj/assets.o $(WB)/sparql-c/lib/libsparql_pg.a -L$(WIN_PQ) -lpq -lws2_32 -lpthread

clean:
	rm -rf build build-san build-fuzz

FORCE:
