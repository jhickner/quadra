PG_CONFIG ?= pg_config
PG_INC := $(shell $(PG_CONFIG) --includedir)
PG_LIB := $(shell $(PG_CONFIG) --libdir)

PGQ_DIR := mappings/quad/pg
PGQ_SRC := $(wildcard $(PGQ_DIR)/*.c)
PGQ_OBJ := $(PGQ_SRC:%.c=$(B)/obj/%.o)
TOOL_PG_OBJ := $(B)/obj/tools/sparql-pg-eval.o
PREFIX ?= /usr/local
SERD_SRC := $(wildcard $(PGQ_DIR)/vendor/serd/src/*.c)
SERD_OBJ := $(SERD_SRC:%.c=$(B)/obj/%.o)
PGQ_CFLAGS := $(OPT) $(WARN) $(SPC_INC) -I$(PGQ_DIR) -isystem $(PGQ_DIR)/vendor/serd/include -I$(PG_INC) -DSERD_STATIC -DSERD_API=

all: $(B)/lib/libsparql_pg.a $(B)/lib/sparql-pg.pc $(B)/bin/sparql-pg-eval

.PHONY: install

$(PGQ_OBJ) $(TOOL_PG_OBJ): $(B)/obj/%.o: %.c $(PGQ_DIR)/pgc.h $(PGQ_DIR)/sparql_pg.h lib/include/sparql.h $(SPC_HDR)
	@mkdir -p $(dir $@)
	$(CC) $(PGQ_CFLAGS) -c $< -o $@

$(SERD_OBJ): $(B)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -std=gnu11 -w -isystem $(PGQ_DIR)/vendor/serd/include -DSERD_STATIC -DSERD_API= -D_POSIX_C_SOURCE=200809L -c $< -o $@

$(B)/gen/pgc_sql.c: mappings/quad/schema.sql dialects/pg/funcs.sql
	@mkdir -p $(dir $@)
	{ echo "const char pgc_schema_sql[] ="; sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' mappings/quad/schema.sql; echo ";"; \
	  echo "const char pgc_funcs_sql[] ="; sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' dialects/pg/funcs.sql; echo ";"; } > $@

$(B)/obj/gen/pgc_sql.o: $(B)/gen/pgc_sql.c
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -c $< -o $@

$(B)/lib/libsparql_pg.a: $(LIB_OBJ) $(SPC_OBJ) $(PGQ_OBJ) $(SERD_OBJ) $(B)/obj/gen/pgc_sql.o
	@mkdir -p $(dir $@)
	@rm -f $@
	ar rcs $@ $^

PC_TEXT = printf 'prefix=%s\nincludedir=$${prefix}/include\nlibdir=$${prefix}/lib\n\nName: sparql-pg\nDescription: SPARQL 1.1 query and update over Postgres (quad store)\nVersion: 1.0.0\nCflags: -I$${includedir} -I%s\nLibs: -L$${libdir} -lsparql_pg -L%s -lpq\n' '$(PREFIX)' '$(PG_INC)' '$(PG_LIB)'

$(B)/lib/sparql-pg.pc: $(PGQ_DIR)/pg.mk FORCE
	@mkdir -p $(dir $@)
	@$(PC_TEXT) > $@.tmp && (cmp -s $@.tmp $@ || mv $@.tmp $@); rm -f $@.tmp

$(B)/bin/sparql-pg-eval: $(TOOL_PG_OBJ) $(B)/lib/libsparql_pg.a
	@mkdir -p $(dir $@)
	$(CC) $(OPT) -o $@ $^ -L$(PG_LIB) -lpq

install: $(B)/lib/libsparql_pg.a $(B)/lib/sparql-pg.pc $(B)/bin/sparql-pg-eval
	install -d $(DESTDIR)$(PREFIX)/include $(DESTDIR)$(PREFIX)/lib/pkgconfig $(DESTDIR)$(PREFIX)/bin
	install -m 644 lib/include/sparql.h $(PGQ_DIR)/sparql_pg.h $(DESTDIR)$(PREFIX)/include
	install -m 644 $(B)/lib/libsparql_pg.a $(DESTDIR)$(PREFIX)/lib
	$(PC_TEXT) > $(DESTDIR)$(PREFIX)/lib/pkgconfig/sparql-pg.pc
	install -m 755 $(B)/bin/sparql-pg-eval $(DESTDIR)$(PREFIX)/bin

FORCE:
