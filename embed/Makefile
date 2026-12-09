B ?= $(abspath ../build)
LLAMA_REPO ?= https://github.com/ggml-org/llama.cpp.git
LLAMA_REV ?= 1579b02545274244eb159d204218d8dfab37baf0
LLAMA_SRC ?= $(B)/llama.cpp
LB := $(B)/embed/llama
EB := $(B)/embed
MODEL := $(B)/models/nomic-embed-text.gguf
MODEL_SHA := 970aa74c0a90ef7482477cf803618e776e173c007bf957f635f1015bfcfef0e6
MODEL_URL ?= https://registry.ollama.ai/v2/library/nomic-embed-text/blobs/sha256:$(MODEL_SHA)
OLLAMA_BLOB := $(HOME)/.ollama/models/blobs/sha256-$(MODEL_SHA)
JOBS ?= 8
NATIVE ?= ON
UNAME := $(shell uname -s)
WARN := -std=c11 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE -Wall -Wextra -Werror
HARDEN := -O2 -g -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fPIE
SAN := -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all

CMAKE_FLAGS := -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DLLAMA_BUILD_COMMON=OFF -DLLAMA_BUILD_TESTS=OFF \
	-DLLAMA_BUILD_TOOLS=OFF -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_SERVER=OFF -DLLAMA_BUILD_APP=OFF -DLLAMA_OPENSSL=OFF \
	-DLLAMA_SUBPROCESS=OFF -DLLAMA_BUILD_IS_DEV=OFF -DGGML_BLAS=OFF -DGGML_OPENMP=OFF -DGGML_NATIVE=$(NATIVE)
LLAMA_LIBS := $(LB)/src/libllama.a $(LB)/ggml/src/libggml.a $(LB)/ggml/src/libggml-cpu.a $(LB)/ggml/src/libggml-base.a

ifeq ($(UNAME),Darwin)
CMAKE_FLAGS += -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON
LLAMA_LIBS += $(LB)/ggml/src/ggml-metal/libggml-metal.a
LDLIBS := -lc++ -framework Foundation -framework Metal -framework MetalKit -framework Accelerate -lm
FUZZ_LINK := -fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp $(firstword $(wildcard /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a /usr/local/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a))
else
CMAKE_FLAGS += -DGGML_METAL=OFF
LDLIBS := -lstdc++ -lpthread -lm
HARDEN_LD := -pie -Wl,-z,relro,-z,now
FUZZ_LINK := -fsanitize=fuzzer
endif

.PHONY: all lib cli model ldflags asan fuzz clean

all: lib cli model

lib: $(EB)/libqembed.a

cli: $(B)/bin/qembed

model: $(MODEL)

asan: $(EB)/asan/qembed

fuzz: $(EB)/fuzz/qembed-fuzz

ldflags:
	@echo $(EB)/libqembed.a $(LDLIBS)

$(LLAMA_SRC)/CMakeLists.txt:
	@mkdir -p $(LLAMA_SRC)
	git -C $(LLAMA_SRC) init -q
	git -C $(LLAMA_SRC) fetch -q --depth 1 $(LLAMA_REPO) $(LLAMA_REV)
	git -C $(LLAMA_SRC) checkout -q FETCH_HEAD

$(LB)/CMakeCache.txt: $(LLAMA_SRC)/CMakeLists.txt
	cmake -S $(LLAMA_SRC) -B $(LB) $(CMAKE_FLAGS) > $(EB)/configure.log

$(LB)/src/libllama.a: $(LB)/CMakeCache.txt
	cmake --build $(LB) --target llama -j $(JOBS) > $(EB)/build.log

$(EB)/qembed.o: qembed.c qembed.h $(LB)/src/libllama.a
	$(CC) $(HARDEN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -c -o $@ $<

$(EB)/libqembed.a: $(EB)/qembed.o $(LB)/src/libllama.a
	@rm -f $@
ifeq ($(UNAME),Darwin)
	libtool -static -o $@ $(EB)/qembed.o $(LLAMA_LIBS) 2>/dev/null
else
	(echo "create $@"; echo "addmod $(EB)/qembed.o"; for l in $(LLAMA_LIBS); do echo "addlib $$l"; done; echo save; echo end) | ar -M
endif

$(B)/bin/qembed: qembed-cli.c qembed.h $(EB)/libqembed.a
	@mkdir -p $(dir $@)
	$(CC) $(HARDEN) $(WARN) -o $@ $< $(EB)/libqembed.a $(LDLIBS) $(HARDEN_LD)

$(EB)/asan/qembed: qembed-cli.c qembed.c qembed.h $(LB)/src/libllama.a
	@mkdir -p $(dir $@)
	$(CC) $(SAN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -o $@ qembed-cli.c qembed.c $(LLAMA_LIBS) $(LDLIBS)

$(EB)/fuzz/qembed-fuzz: qembed-fuzz.c qembed.c qembed.h $(LB)/src/libllama.a
	@mkdir -p $(dir $@)
	$(CC) $(SAN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -o $@ qembed-fuzz.c qembed.c $(LLAMA_LIBS) $(FUZZ_LINK) $(LDLIBS)

$(MODEL):
	@mkdir -p $(dir $@)
	if [ -r $(OLLAMA_BLOB) ]; then cp -c $(OLLAMA_BLOB) $@.tmp 2>/dev/null || cp $(OLLAMA_BLOB) $@.tmp; \
	else curl -fsSL -o $@.tmp $(MODEL_URL); fi
	@sum=$$( (shasum -a 256 $@.tmp 2>/dev/null || sha256sum $@.tmp) | cut -d' ' -f1); \
	if [ "$$sum" != "$(MODEL_SHA)" ]; then echo "model sha256 $$sum, expected $(MODEL_SHA)"; rm -f $@.tmp; exit 1; fi
	mv $@.tmp $@

clean:
	rm -rf $(EB) $(B)/bin/qembed
