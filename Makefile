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
MBED_VER := 3.6.8
MBED_SHA := bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
MBED_SRC := $(abspath build)/mbedtls-$(MBED_VER)
MBED_INC := -isystem $(MBED_SRC)/include -DMBEDTLS_USER_CONFIG_FILE='"tls_config.h"'
EMBED ?= 1
EXE := $(if $(filter Windows_NT,$(OS)),.exe,)
WIN_CC ?= zig cc -target x86_64-windows-gnu
WINDEFS := -D__USE_MINGW_SETJMP_NON_SEH -D__USE_MINGW_ANSI_STDIO=0
WCC = $(WIN_CC) $(WINDEFS)
WIN_CXX ?= zig c++ -target x86_64-windows-gnu
WIN_AR ?= zig ar
WIN_RANLIB ?= zig ranlib
WIN_CXXLIB ?= $(if $(findstring zig,$(WIN_CXX)),-lc++,-lstdc++)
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
OPT += $(if $(EXE),$(WINDEFS))

SRC := $(abspath vendor/sparql-c)
SB := $(B)/sparql-c
QS := vendor/quadra-shacl
A2 := vendor/argon2
A2SRC := $(addprefix $(A2)/src/,argon2.c core.c encoding.c ref.c thread.c blake2/blake2b.c)
A2FLAGS := -std=c99 -I$(A2)/include -I$(A2)/src -DARGON2_NO_THREADS
WARN := -std=c11 -Wall -Wextra -Wpedantic -Werror
DEFS := -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DQUADRA_SHACL $(if $(filter 1,$(EMBED)),-DQUADRA_EMBED)
INC := -Iquadra -I$(B)/gen -I$(SRC)/lib/include -I$(SRC)/core/include -I$(SRC)/dialects/pg -I$(SRC)/mappings/quad -I$(SRC)/mappings/quad/pg \
       -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -I$(QS)/include -I$(A2)/include $(if $(filter 1,$(EMBED)),-I$(QEMBED)/embed) $(MBED_INC)
QSRC := $(wildcard quadra/*.c)
QOBJ := $(QSRC:quadra/%.c=$(B)/obj/quadra/%.o)
WEB := $(wildcard web/*)
EMBED_LIBS := $(if $(filter 1,$(EMBED)),$(shell $(MAKE) -s -C $(QEMBED)/embed ldflags 2>/dev/null))
MBED := $(B)/mbedtls/libmbedtls.a
EMBED_LIB := $(QEMBED)/build/embed/libqembed.a
EMBED_MODEL := $(QEMBED)/build/models/nomic-embed-text.gguf

WB ?= $(B)/win
WEMBED_LIB := $(WB)/embed/libqembed.a
WTOOLS := $(WB)/tools/cc

.PHONY: all quadra engine pgvector embed vendor vendor-shacl fuzz clean win FORCE

all: quadra engine $(if $(EXE),,pgvector)

quadra: $(B)/bin/quadra$(EXE)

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

$(B)/bin/embed-assets$(EXE): quadra/tools/embed.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -o $@ $<

$(B)/gen/assets.c: $(B)/bin/embed-assets$(EXE) $(WEB) onto/schema.sql onto/compact.sql
	@mkdir -p $(dir $@)
	$(B)/bin/embed-assets$(EXE) $@ schema.sql=onto/schema.sql compact.sql=onto/compact.sql $(foreach f,$(WEB),$(f)=$(f))

$(B)/gen/embed.flag: FORCE
	@mkdir -p $(dir $@)
	@echo "$(EMBED) $(QEMBED)" | cmp -s - $@ || echo "$(EMBED) $(QEMBED)" > $@

$(B)/obj/quadra/embed.o: $(B)/gen/embed.flag

$(B)/obj/quadra/%.o: quadra/%.c quadra/*.h $(MBED_SRC)/library/ssl_tls.c
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(WARN) $(DEFS) $(INC) -c $< -o $@

$(B)/obj/qshacl.o: $(QS)/src/*.c $(QS)/src/*.h $(QS)/include/*.h
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -std=c11 -Wall -Wextra -Werror -I$(QS)/src $(INC) -c $(QS)/src/qshacl.c -o $@

define argon2_lib
$(1): $(A2SRC) $(wildcard $(A2)/src/*.h $(A2)/src/blake2/*.h $(A2)/include/*.h)
	@mkdir -p $$(dir $$@)/a2
	cd $$(dir $$@)/a2 && for f in $(A2SRC); do $(2) $(A2FLAGS:-I%=-I$(CURDIR)/%) -c $(CURDIR)/$$$$f -o $$$$(basename $$$$f .c).o || exit 1; done
	rm -f $$@ && $(3) rcs $$@ $$(dir $$@)/a2/*.o
endef

$(eval $(call argon2_lib,$(B)/obj/argon2.a,$(CC) $(OPT),ar))
$(eval $(call argon2_lib,$(WB)/obj/argon2.a,$(WCC) -O2,$(WIN_AR)))

$(B)/obj/assets.o: $(B)/gen/assets.c quadra/assets.h
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -Iquadra -c $< -o $@

$(MBED_SRC)/library/ssl_tls.c:
	@mkdir -p $(dir $(MBED_SRC))
	curl -fsSL -o $(MBED_SRC).tar.bz2 https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$(MBED_VER)/mbedtls-$(MBED_VER).tar.bz2
	@sum=$$( (shasum -a 256 $(MBED_SRC).tar.bz2 2>/dev/null || sha256sum $(MBED_SRC).tar.bz2) | cut -d' ' -f1); \
	if [ "$$sum" != "$(MBED_SHA)" ]; then echo "mbedtls sha256 $$sum, expected $(MBED_SHA)"; rm -f $(MBED_SRC).tar.bz2; exit 1; fi
	tar -xjf $(MBED_SRC).tar.bz2 -C $(dir $(MBED_SRC)) && rm -f $(MBED_SRC).tar.bz2 && touch $@

define mbed_lib
$(1): $(MBED_SRC)/library/ssl_tls.c quadra/tls_config.h
	@mkdir -p $$(dir $$@)/o
	cd $$(dir $$@)/o && for f in $(MBED_SRC)/library/*.c; do $(2) -std=c99 -I$(MBED_SRC)/include -I$(MBED_SRC)/library -I$(CURDIR)/quadra -DMBEDTLS_USER_CONFIG_FILE='"tls_config.h"' -c $$$$f -o $$$$(basename $$$$f .c).o || exit 1; done
	rm -f $$@ && $(3) rcs $$@ $$(dir $$@)/o/*.o
endef

$(eval $(call mbed_lib,$(MBED),$(CC) $(OPT),ar))
$(eval $(call mbed_lib,$(WB)/mbedtls/libmbedtls.a,$(WCC) -O2,$(WIN_AR)))

$(EMBED_LIB):
	$(MAKE) -C $(QEMBED)/embed lib

$(EMBED_MODEL):
	$(MAKE) -C $(QEMBED)/embed model

$(WTOOLS): FORCE
	@mkdir -p $(WB)/tools
	@printf '#!/bin/sh\nexec $(WIN_AR) "$$@"\n' > $(WB)/tools/ar
	@printf '#!/bin/sh\nexec $(WIN_RANLIB) "$$@"\n' > $(WB)/tools/ranlib
	@printf '#!/bin/sh\nexec $(WIN_CC) "$$@"\n' > $(WB)/tools/cc
	@printf '#!/bin/sh\nexec $(WIN_CXX) "$$@"\n' > $(WB)/tools/c++
	@chmod +x $(WB)/tools/ar $(WB)/tools/ranlib $(WB)/tools/cc $(WB)/tools/c++

$(WEMBED_LIB): $(WTOOLS) FORCE
	$(MAKE) -C $(QEMBED)/embed lib TARGET=Windows EB=$(WB)/embed CC="$(WCC)" AR=$(WB)/tools/ar HARDEN=-O2 NATIVE=OFF \
	  CMAKE_XFLAGS="-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=x86_64 -DCMAKE_C_COMPILER=$(WB)/tools/cc -DCMAKE_CXX_COMPILER=$(WB)/tools/c++ -DCMAKE_AR=$(WB)/tools/ar -DCMAKE_RANLIB=$(WB)/tools/ranlib -DGGML_AVX=ON -DGGML_AVX2=ON -DGGML_FMA=ON -DGGML_F16C=ON"

$(B)/bin/quadra$(EXE): $(QOBJ) $(B)/obj/qshacl.o $(B)/obj/assets.o $(B)/obj/argon2.a $(B)/lib/libsparql_pg.a $(MBED) $(if $(filter 1,$(EMBED)),$(EMBED_LIB) $(EMBED_MODEL))
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -o $@ $(QOBJ) $(B)/obj/qshacl.o $(B)/obj/assets.o $(B)/obj/argon2.a $(B)/lib/libsparql_pg.a $(MBED) -L$(PG_LIB) -lpq -lm -lpthread $(if $(EXE),-lws2_32 -lbcrypt -lcrypt32) $(EMBED_LIBS) $(LDOPT)

$(B)/bin/onto-engine$(EXE): engine/onto-engine.c $(B)/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(B)/lib/libsparql_pg.a -L$(PG_LIB) -lpq -lm

$(WB)/bin/onto-engine.exe: engine/onto-engine.c FORCE
	@mkdir -p $(WB)/tools $(dir $@)
	@printf '#!/bin/sh\nexec $(WIN_AR) "$$@"\n' > $(WB)/tools/ar && chmod +x $(WB)/tools/ar
	PATH="$(WB)/tools:$$PATH" $(MAKE) -C $(SRC) B=$(WB)/sparql-c CC="$(WCC)" $(WB)/sparql-c/lib/libsparql_pg.a
	$(WCC) -O2 -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(WB)/sparql-c/lib/libsparql_pg.a -L$(WIN_PQ) -lpq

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

$(eval $(call mbed_lib,$(FB)/mbedtls/libmbedtls.a,$(FUZZ_CC) -O1 -g,ar))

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

$(eval $(call argon2_lib,$(FB)/argon2/argon2.a,$(FUZZ_CC) -O1 -g $(FSAN),ar))

$(FB)/bin/fuzz-%: quadra/fuzz/fuzz_%.c $(FUZZ_LIB) $(B)/gen/assets.c $(FB)/sparql-c/lib/libsparql_pg.a $(FB)/libFuzzer.a $(FB)/mbedtls/libmbedtls.a $(FB)/argon2/argon2.a
	@mkdir -p $(dir $@)
	$(FUZZ_CXX) -x c -std=c11 -O1 -g $(FSAN) $(SANCOV) $(WARN) $(filter-out -DQUADRA_EMBED,$(DEFS)) $(INC) -I$(QS)/src -o $@ $< $(FUZZ_LIB) $(QS)/src/qshacl.c $(B)/gen/assets.c \
	  -x none $(FB)/sparql-c/lib/libsparql_pg.a $(FB)/libFuzzer.a $(FB)/mbedtls/libmbedtls.a $(FB)/argon2/argon2.a -L$(PG_LIB) -lpq -lm -lpthread -lc++

WOBJ := $(QSRC:quadra/%.c=$(WB)/obj/quadra/%.o)

$(WB)/sparql-c/lib/libsparql_pg.a: FORCE
	@mkdir -p $(WB)/tools
	@printf '#!/bin/sh\nexec $(WIN_AR) "$$@"\n' > $(WB)/tools/ar && chmod +x $(WB)/tools/ar
	PATH="$(WB)/tools:$$PATH" $(MAKE) -s -C $(SRC) B=$(WB)/sparql-c CC="$(WCC)" $(WB)/sparql-c/lib/libsparql_pg.a

$(WB)/obj/quadra/%.o: quadra/%.c quadra/*.h $(MBED_SRC)/library/ssl_tls.c
	@mkdir -p $(dir $@)
	$(WCC) -O2 $(WARN) -D_POSIX_C_SOURCE=200809L -DQUADRA_SHACL $(if $(filter 1,$(EMBED)),-DQUADRA_EMBED) $(INC) -c $< -o $@

$(WB)/obj/quadra/embed.o: $(B)/gen/embed.flag

$(WB)/obj/qshacl.o: $(QS)/src/*.c $(QS)/src/*.h $(QS)/include/*.h
	@mkdir -p $(dir $@)
	$(WCC) -O2 -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -I$(QS)/src $(INC) -c $(QS)/src/qshacl.c -o $@

$(WB)/obj/assets.o: $(B)/gen/assets.c quadra/assets.h
	@mkdir -p $(dir $@)
	$(WCC) -O2 -Iquadra -c $< -o $@

$(WB)/bin/quadra.exe: $(WOBJ) $(WB)/obj/qshacl.o $(WB)/obj/assets.o $(WB)/obj/argon2.a $(WB)/sparql-c/lib/libsparql_pg.a $(WB)/mbedtls/libmbedtls.a $(if $(filter 1,$(EMBED)),$(WEMBED_LIB) $(EMBED_MODEL))
	@mkdir -p $(dir $@)
	$(WCC) -O2 -o $@ $(WOBJ) $(WB)/obj/qshacl.o $(WB)/obj/assets.o $(WB)/obj/argon2.a $(WB)/sparql-c/lib/libsparql_pg.a $(WB)/mbedtls/libmbedtls.a $(if $(filter 1,$(EMBED)),$(WEMBED_LIB) $(WIN_CXXLIB)) -L$(WIN_PQ) -lpq -lws2_32 -lpthread -lbcrypt -lcrypt32

clean:
	rm -rf build build-san build-fuzz

FORCE:
