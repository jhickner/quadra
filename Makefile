SPARQL_C ?= $(abspath ../sparql-c)
SPARQL_C_REV ?= main
B := $(abspath build)
SRC := $(abspath $(or $(SPARQL_C_SRC),vendor/sparql-c))
SB := $(B)/sparql-c
PG_INC := $(shell pg_config --includedir)
PG_LIB := $(shell pg_config --libdir)
PG_SHARE := $(shell pg_config --sharedir)
PGVECTOR_REV ?= v0.8.1

.PHONY: all engine pgvector embed vendor clean

all: engine pgvector

engine: $(B)/bin/onto-engine

pgvector: $(PG_SHARE)/extension/vector.control

embed:
	$(MAKE) -C embed B=$(B)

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

$(B)/bin/onto-engine: engine/onto-engine.c $(SB)/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -std=c11 -Wall -Wextra -Werror -I$(SRC)/lib/include -I$(SRC)/mappings/quad/pg -isystem $(SRC)/mappings/quad/pg/vendor/serd/include -DSERD_STATIC -DSERD_API= -I$(PG_INC) -o $@ $< $(SB)/lib/libsparql_pg.a -L$(PG_LIB) -lpq -lm

clean:
	rm -rf $(B)

FORCE:
