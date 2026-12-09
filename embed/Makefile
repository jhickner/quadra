B ?= $(abspath ../build)
LLAMA_REPO ?= https://github.com/ggml-org/llama.cpp.git
LLAMA_REV ?= 1579b02545274244eb159d204218d8dfab37baf0
LLAMA_SRC ?= $(B)/llama.cpp
UNAME := $(shell uname -s)
TARGET ?= $(if $(filter Windows_NT,$(OS)),Windows,$(UNAME))
CXXLIB ?= -lstdc++
GP := $(if $(filter Windows,$(TARGET)),,lib)
EB ?= $(B)/embed
LB := $(EB)/llama
MODEL := $(B)/models/nomic-embed-text.gguf
MODEL_SHA := 970aa74c0a90ef7482477cf803618e776e173c007bf957f635f1015bfcfef0e6
MODEL_URL ?= https://registry.ollama.ai/v2/library/nomic-embed-text/blobs/sha256:$(MODEL_SHA)
OLLAMA_BLOB := $(HOME)/.ollama/models/blobs/sha256-$(MODEL_SHA)
JOBS ?= 8
NATIVE ?= ON
WARN := -std=c11 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE -Wall -Wextra -Werror
HARDEN := -O2 -g -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fPIE
SAN := -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
COV := -fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp
LBF := $(EB)/llama-fuzz
LLAMA_FUZZ_LIBS := $(LBF)/src/libllama.a $(LBF)/ggml/src/$(GP)ggml.a $(LBF)/ggml/src/$(GP)ggml-cpu.a $(LBF)/ggml/src/$(GP)ggml-base.a
FUZZ_TIME ?= 600
FUZZ_JOBS ?= 4

CMAKE_FLAGS := -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DLLAMA_BUILD_COMMON=OFF -DLLAMA_BUILD_TESTS=OFF \
	-DLLAMA_BUILD_TOOLS=OFF -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_SERVER=OFF -DLLAMA_BUILD_APP=OFF -DLLAMA_OPENSSL=OFF \
	-DLLAMA_SUBPROCESS=OFF -DLLAMA_BUILD_IS_DEV=OFF -DGGML_BLAS=OFF -DGGML_OPENMP=OFF -DGGML_NATIVE=$(NATIVE) $(CMAKE_XFLAGS)
LLAMA_LIBS := $(LB)/src/libllama.a $(LB)/ggml/src/$(GP)ggml.a $(LB)/ggml/src/$(GP)ggml-cpu.a $(LB)/ggml/src/$(GP)ggml-base.a

ifeq ($(TARGET),Darwin)
CMAKE_FLAGS += -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON
LLAMA_LIBS += $(LB)/ggml/src/ggml-metal/$(GP)ggml-metal.a
LDLIBS := -lc++ -framework Foundation -framework Metal -framework MetalKit -framework Accelerate -lm
FUZZ_LDLIBS := -lc++ -framework Accelerate -lm
FUZZ_LINK := $(firstword $(wildcard /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a /usr/local/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a))
else ifeq ($(TARGET),Windows)
CMAKE_FLAGS += -DGGML_METAL=OFF
LDLIBS := $(CXXLIB) -lpthread -lm
else
CMAKE_FLAGS += -DGGML_METAL=OFF
LDLIBS := -lstdc++ -lpthread -lm
FUZZ_LDLIBS := $(LDLIBS)
HARDEN_LD := -pie -Wl,-z,relro,-z,now
FUZZ_LINK := -fsanitize=fuzzer
endif

.PHONY: all lib cli model ldflags asan fuzz fuzz-run clean

all: lib cli model

lib: $(EB)/libqembed.a

cli: $(B)/bin/qembed

model: $(MODEL)

asan: $(EB)/asan/qembed

fuzz: $(EB)/fuzz/qembed-fuzz $(EB)/fuzz/qembed-fuzz-tok

fuzz-run: fuzz model
	@mkdir -p $(EB)/fuzz/corpus-tok $(EB)/fuzz/corpus-embed $(EB)/fuzz/crashes
	cd $(EB)/fuzz && export QEMBED_FUZZ_MODEL=$(MODEL) && \
	{ ./qembed-fuzz-tok -dict=$(CURDIR)/fuzz.dict -max_len=16384 -len_control=0 -max_total_time=$(FUZZ_TIME) -fork=$(FUZZ_JOBS) -ignore_crashes=1 -ignore_ooms=1 -ignore_timeouts=1 -artifact_prefix=crashes/tok- corpus-tok $(CURDIR)/fuzz-seeds > tok.log 2>&1 & \
	./qembed-fuzz -dict=$(CURDIR)/fuzz.dict -max_len=4096 -max_total_time=$(FUZZ_TIME) -fork=$(FUZZ_JOBS) -ignore_crashes=1 -ignore_ooms=1 -ignore_timeouts=1 -artifact_prefix=crashes/embed- corpus-embed $(CURDIR)/fuzz-seeds > embed.log 2>&1; wait; }
	@ls $(EB)/fuzz/crashes

ldflags:
	@echo $(EB)/libqembed.a $(LDLIBS)

$(LLAMA_SRC)/CMakeLists.txt:
	@mkdir -p $(LLAMA_SRC)
	git -C $(LLAMA_SRC) init -q
	git -C $(LLAMA_SRC) fetch -q --depth 1 $(LLAMA_REPO) $(LLAMA_REV)
	git -C $(LLAMA_SRC) checkout -q FETCH_HEAD

$(LB)/CMakeCache.txt: $(LLAMA_SRC)/CMakeLists.txt
	@mkdir -p $(EB)
	cmake -S $(LLAMA_SRC) -B $(LB) $(CMAKE_FLAGS) > $(EB)/configure.log

$(LB)/src/libllama.a: $(LB)/CMakeCache.txt
	cmake --build $(LB) --target llama -j $(JOBS) > $(EB)/build.log

$(EB)/qembed.o: qembed.c qembed.h $(LB)/src/libllama.a
	$(CC) $(HARDEN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -c -o $@ $<

$(EB)/libqembed.a: $(EB)/qembed.o $(LB)/src/libllama.a
	@rm -f $@
ifeq ($(TARGET),Darwin)
	libtool -static -o $@ $(EB)/qembed.o $(LLAMA_LIBS) 2>/dev/null
else
	(echo "create $@"; echo "addmod $(EB)/qembed.o"; for l in $(LLAMA_LIBS); do echo "addlib $$l"; done; echo save; echo end) | $(AR) -M
endif

$(B)/bin/qembed: qembed-cli.c qembed.h $(EB)/libqembed.a
	@mkdir -p $(dir $@)
	$(CC) $(HARDEN) $(WARN) -o $@ $< $(EB)/libqembed.a $(LDLIBS) $(HARDEN_LD)

$(EB)/asan/qembed: qembed-cli.c qembed.c qembed.h $(LB)/src/libllama.a
	@mkdir -p $(dir $@)
	$(CC) $(SAN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -o $@ qembed-cli.c qembed.c $(LLAMA_LIBS) $(LDLIBS)

$(LBF)/CMakeCache.txt: $(LLAMA_SRC)/CMakeLists.txt
	cmake -S $(LLAMA_SRC) -B $(LBF) $(filter-out -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON,$(CMAKE_FLAGS)) -DGGML_METAL=OFF -DCMAKE_BUILD_TYPE= \
		-DCMAKE_C_FLAGS="$(SAN) $(COV)" -DCMAKE_CXX_FLAGS="$(SAN) $(COV)" > $(EB)/configure-fuzz.log

$(LBF)/src/libllama.a: $(LBF)/CMakeCache.txt
	cmake --build $(LBF) --target llama -j $(JOBS) > $(EB)/build-fuzz.log

$(EB)/fuzz/qembed-fuzz: qembed-fuzz.c qembed.c qembed.h $(LBF)/src/libllama.a $(LB)/src/libllama.a
	@mkdir -p $(dir $@)
	$(CC) $(SAN) $(COV) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -o $@ qembed-fuzz.c qembed.c $(LBF)/src/libllama.a $(filter-out $(LB)/src/libllama.a,$(LLAMA_LIBS)) $(FUZZ_LINK) $(LDLIBS)

$(EB)/fuzz/qembed-fuzz-tok: qembed-fuzz-tok.c qembed.c qembed.h $(LBF)/src/libllama.a
	@mkdir -p $(dir $@)
	$(CC) $(SAN) $(COV) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -o $@ qembed-fuzz-tok.c $(LLAMA_FUZZ_LIBS) $(FUZZ_LINK) $(FUZZ_LDLIBS)

$(MODEL):
	@mkdir -p $(dir $@)
	if [ -r $(OLLAMA_BLOB) ]; then cp -c $(OLLAMA_BLOB) $@.tmp 2>/dev/null || cp $(OLLAMA_BLOB) $@.tmp; \
	else curl -fsSL -o $@.tmp $(MODEL_URL); fi
	@sum=$$( (shasum -a 256 $@.tmp 2>/dev/null || sha256sum $@.tmp) | cut -d' ' -f1); \
	if [ "$$sum" != "$(MODEL_SHA)" ]; then echo "model sha256 $$sum, expected $(MODEL_SHA)"; rm -f $@.tmp; exit 1; fi
	mv $@.tmp $@

clean:
	rm -rf $(EB) $(B)/bin/qembed
