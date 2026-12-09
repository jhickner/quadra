UNAME := $(shell uname)
SOEXT := $(if $(filter Darwin,$(UNAME)),dylib,so)
SHARED := $(if $(filter Darwin,$(UNAME)),-dynamiclib -install_name @rpath/libsparql.$(SOEXT),-shared)

CC ?= cc
B ?= build
OPT ?= -O2 -g
WARN := -std=c11 -Wall -Wextra -Wpedantic -Werror
CFLAGS_LIB := $(OPT) $(WARN) -fPIC -fvisibility=hidden -Ilib/include

LIB_SRC := $(wildcard lib/src/*.c)
LIB_OBJ := $(LIB_SRC:%.c=$(B)/obj/%.o)

SPC_INC := -Ilib/include -Icore/include -Idialects/sqlite -Idialects/pg -Imappings/r2rml -Imappings/quad
SPC_SRC := $(wildcard core/src/*.c) dialects/sqlite/sqlite.c dialects/pg/pg.c mappings/r2rml/r2rml.c mappings/quad/quad.c
SPC_OBJ := $(SPC_SRC:%.c=$(B)/obj/%.o)
SPC_HDR := core/include/spc.h $(wildcard dialects/*/*.h mappings/*/*.h)

.PHONY: all lib clean

all: lib $(B)/lib/libspc.a $(B)/bin/sparql-parse

lib: $(B)/lib/libsparql.a $(B)/lib/libsparql.$(SOEXT)

$(B)/obj/%.o: %.c lib/include/sparql.h $(wildcard lib/src/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_LIB) -c $< -o $@

$(SPC_OBJ): $(B)/obj/%.o: %.c lib/include/sparql.h $(SPC_HDR)
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(WARN) -fPIC $(SPC_INC) -c $< -o $@

$(B)/lib/libspc.a: $(SPC_OBJ)
	@mkdir -p $(dir $@)
	@rm -f $@
	ar rcs $@ $^

$(B)/lib/libsparql.a: $(LIB_OBJ)
	@mkdir -p $(dir $@)
	@rm -f $@
	ar rcs $@ $^

$(B)/lib/libsparql.$(SOEXT): $(LIB_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(SHARED) -o $@ $^

$(B)/bin/sparql-parse: lib/tools/sparql-parse.c $(B)/lib/libsparql.a
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(WARN) -Ilib/include -o $@ $< $(B)/lib/libsparql.a

-include mappings/quad/pg/pg.mk
-include w3c/w3c.mk
-include tools/sqlite.mk

clean:
	rm -rf $(B)
