SPARQL_C ?= $(abspath ../sparql-c)
SPARQL_C_REV ?= main
B := $(abspath build)
SRC := $(abspath $(or $(SPARQL_C_SRC),vendor/sparql-c))
SB := $(B)/sparql-c
PG_INC := $(shell pg_config --includedir)
PG_LIB := $(shell pg_config --libdir)
PG_SHARE := $(shell pg_config --sharedir)
PGVECTOR_REV ?= v0.8.1
EXE := $(if $(filter Windows_NT,$(OS)),.exe,)
WIN_CC ?= zig cc -target x86_64-windows-gnu
WIN_AR ?= zig ar
WIN_PQ ?= $(B)/win/lib
WB := $(B)/win

.PHONY: all engine pgvector vendor clean win

all: engine $(if $(EXE),,pgvector)

engine: $(B)/bin/onto-engine$(EXE)

win: $(WB)/bin/onto-engine.exe

pgvector: $(PG_SHARE)/extension/vector.control

$(PG_SHARE)/extension/vector.control:
	@test -d $(B)/pgvector || git clone -q --depth 1 --branch $(PGVECTOR_REV) https://github.com/pgvector/pgvector.git $(B)/pgvector
	$(MAKE) -C $(B)/pgvector PG_CONFIG=$(shell which pg_config)
	$(MAKE) -C $(B)/pgvector install PG_CONFIG=$(shell which pg_config)

vendor:
	@rev=$$(git -C $(SPARQL_C) rev-parse --short $(SPARQL_C_REV)); \
	rm -rf vendor/sparql-c && mkdir -p vendor/sparql-c && \
	git -C $(SPARQL_C) archive $$rev Makefile lib core dialects mappings | tar -x -C vendor/sparql-c && \
	echo $$rev > vendor/sparql-c/REVISION && echo "vendor/sparql-c at $$rev"

$(SB)/lib/libsparql_pg.a: FORCE
	$(MAKE) -C $(SRC) B=$(SB) $(SB)/lib/libsparql_pg.a
	@touch $@

$(B)/bin/onto-engine$(EXE): engine/onto-engine.c $(SB)/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(SB)/lib/libsparql_pg.a -L$(PG_LIB) -lpq -lm

$(WB)/bin/onto-engine.exe: engine/onto-engine.c FORCE
	@mkdir -p $(WB)/tools $(dir $@)
	@printf '#!/bin/sh\nexec $(WIN_AR) "$$@"\n' > $(WB)/tools/ar && chmod +x $(WB)/tools/ar
	PATH="$(WB)/tools:$$PATH" $(MAKE) -C $(SRC) B=$(WB)/sparql-c CC="$(WIN_CC)" $(WB)/sparql-c/lib/libsparql_pg.a
	$(WIN_CC) -O2 -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(WB)/sparql-c/lib/libsparql_pg.a -L$(WIN_PQ) -lpq

clean:
	rm -rf $(B)

FORCE:
