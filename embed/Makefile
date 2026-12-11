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
BIN ?= $(B)/bin
VULKAN ?= $(if $(filter Darwin,$(TARGET)),0,auto)
VK_CROSS := $(if $(filter Windows,$(TARGET)),$(if $(filter Windows_NT,$(OS)),,cross))
VK_SDK := $(if $(VULKAN_SDK),$(shell cygpath -m '$(VULKAN_SDK)' 2>/dev/null || echo '$(subst \,/,$(VULKAN_SDK))'))
VK_PC := $(shell pkg-config --exists vulkan 2>/dev/null && echo pkg-config)
VK_DIRS := $(VK_SDK)/include $(VK_SDK)/Include $(shell pkg-config --variable=includedir vulkan 2>/dev/null) /opt/homebrew/include /usr/local/include /usr/include
VK_GLSLC := $(firstword $(wildcard $(VK_SDK)/bin/glslc $(VK_SDK)/Bin/glslc.exe) $(shell command -v glslc 2>/dev/null))
VK_HPP := $(firstword $(wildcard $(addsuffix /vulkan/vulkan.hpp,$(VK_DIRS))))
VK_SPV := $(firstword $(wildcard $(addsuffix /spirv/unified1/spirv.hpp,$(VK_DIRS)) $(addsuffix /spirv-headers/spirv.hpp,$(VK_DIRS))))
VK_SPV_CMAKE := $(patsubst %/SPIRV-HeadersConfig.cmake,%,$(firstword $(wildcard $(foreach d,$(VK_SDK)/Lib/cmake $(VK_SDK)/lib/cmake $(VK_SDK)/share/cmake \
	$(foreach i,$(VK_DIRS),$(i)/../share/cmake $(i)/../lib/cmake),$(d)/SPIRV-Headers/SPIRV-HeadersConfig.cmake))))
VK_LOADER := $(or $(VK_CROSS),$(if $(VK_SDK),VULKAN_SDK),$(VK_PC))
COMMA := ,
SPACE := $(subst ,, )
VK_MISSING := $(if $(VK_GLSLC),,glslc) $(if $(VK_HPP),,vulkan/vulkan.hpp) $(if $(VK_SPV),,spirv/unified1/spirv.hpp) $(if $(VK_LOADER),,vulkan-loader)
VK_MISSING := $(strip $(VK_MISSING))
VK_OK := $(and $(VK_GLSLC),$(VK_HPP),$(VK_SPV),$(VK_LOADER))
VK_ON := $(if $(filter 1 ON on yes,$(VULKAN)),1,$(if $(and $(filter auto,$(VULKAN)),$(VK_OK)),1))
VK_LIBDIR := $(if $(VK_CROSS),$(EB)/vulkan,$(if $(VK_SDK),$(VK_SDK)/$(if $(filter Windows,$(TARGET)),Lib,lib)))
VK_LDLIBS := $(if $(VK_LIBDIR),-L$(VK_LIBDIR) -l$(if $(filter Windows,$(TARGET)),vulkan-1,vulkan),$(shell pkg-config --libs vulkan 2>/dev/null))
DLLTOOL ?= $(if $(shell command -v zig 2>/dev/null),zig dlltool,x86_64-w64-mingw32-dlltool)
VK_DEF := vkGetInstanceProcAddr vkGetDeviceProcAddr vkGetPhysicalDeviceFeatures2 vkCmdCopyBuffer

CMAKE_FLAGS := -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DLLAMA_BUILD_COMMON=OFF -DLLAMA_BUILD_TESTS=OFF \
	-DLLAMA_BUILD_TOOLS=OFF -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_SERVER=OFF -DLLAMA_BUILD_APP=OFF -DLLAMA_OPENSSL=OFF \
	-DLLAMA_SUBPROCESS=OFF -DLLAMA_BUILD_IS_DEV=OFF -DGGML_BLAS=OFF -DGGML_OPENMP=OFF -DGGML_NATIVE=$(NATIVE) $(CMAKE_XFLAGS)
LLAMA_LIBS := $(LB)/src/libllama.a $(LB)/ggml/src/$(GP)ggml.a $(LB)/ggml/src/$(GP)ggml-cpu.a $(LB)/ggml/src/$(GP)ggml-base.a

ifeq ($(VK_ON),1)
CMAKE_FLAGS += -DGGML_VULKAN=ON $(if $(VK_GLSLC),-DVulkan_GLSLC_EXECUTABLE=$(VK_GLSLC)) $(if $(VK_SPV_CMAKE),-DSPIRV-Headers_DIR=$(VK_SPV_CMAKE))
CMAKE_FLAGS += $(if $(VK_CROSS),-DVulkan_INCLUDE_DIR=$(patsubst %/vulkan/vulkan.hpp,%,$(VK_HPP)) -DVulkan_LIBRARY=$(EB)/vulkan/libvulkan-1.a)
LLAMA_LIBS += $(LB)/ggml/src/ggml-vulkan/$(GP)ggml-vulkan.a
else
CMAKE_FLAGS += -DGGML_VULKAN=OFF
endif

ifeq ($(TARGET)$(VK_ON),Darwin1)
CMAKE_FLAGS += -DGGML_METAL=OFF
LDLIBS := -lc++ -framework Foundation -framework Accelerate $(VK_LDLIBS) -lm
FUZZ_LDLIBS := -lc++ -framework Accelerate -lm
FUZZ_LINK := $(firstword $(wildcard /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a /usr/local/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a))
else ifeq ($(TARGET),Darwin)
CMAKE_FLAGS += -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON
LLAMA_LIBS += $(LB)/ggml/src/ggml-metal/$(GP)ggml-metal.a
LDLIBS := -lc++ -framework Foundation -framework Metal -framework MetalKit -framework Accelerate -lm
FUZZ_LDLIBS := -lc++ -framework Accelerate -lm
FUZZ_LINK := $(firstword $(wildcard /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a /usr/local/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a))
else ifeq ($(TARGET),Windows)
CMAKE_FLAGS += -DGGML_METAL=OFF
LDLIBS := $(CXXLIB) $(if $(VK_ON),$(VK_LDLIBS)) -lpthread -lm
else
CMAKE_FLAGS += -DGGML_METAL=OFF
LDLIBS := -lstdc++ $(if $(VK_ON),$(VK_LDLIBS)) -lpthread -lm
FUZZ_LDLIBS := $(LDLIBS)
HARDEN_LD := -pie -Wl,-z,relro,-z,now
FUZZ_LINK := -fsanitize=fuzzer
endif

.PHONY: all lib cli model ldflags backend help asan fuzz fuzz-run clean FORCE

all: lib cli model

lib: $(EB)/libqembed.a

cli: $(BIN)/qembed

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

backend:
	@echo "$(if $(VK_ON),vulkan,$(if $(filter Darwin,$(TARGET)),metal,cpu)) glslc=$(or $(VK_GLSLC),none) vulkan.hpp=$(or $(VK_HPP),none) spirv.hpp=$(or $(VK_SPV),none) loader=$(or $(VK_LOADER),none)"

help:
	@echo "usage: make [all|lib|cli|model|backend|asan|fuzz|fuzz-run|clean] [VAR=value ...]"
	@echo "  VULKAN=auto|1|0   llama.cpp Vulkan backend: auto builds it when the Vulkan SDK is found (default on Windows and Linux),"
	@echo "                    1 requires it, 0 builds without it; on macOS 1 builds Vulkan (MoltenVK) in place of Metal (default 0)"
	@echo "  VULKAN_SDK=DIR    LunarG Vulkan SDK root; else glslc, Vulkan headers and pkg-config vulkan from the path"
	@echo "  EB=DIR BIN=DIR    build and qembed output directories (default $(EB), $(BIN))"
	@echo "  NATIVE=ON|OFF     tune the CPU backend for this machine (default ON)"
	@echo "  JOBS=N            parallel build jobs (default $(JOBS))"
	@echo "  backend           print the GPU backend this build selects and the Vulkan pieces found"

$(EB)/cmake.flags: FORCE
	@mkdir -p $(EB)
ifneq ($(and $(filter 1 ON on yes,$(VULKAN)),$(if $(VK_OK),,1)),)
	@echo "qembed: VULKAN=$(VULKAN) needs the Vulkan SDK; missing $(subst $(SPACE),$(COMMA)$(SPACE),$(VK_MISSING)). Install the LunarG Vulkan SDK (https://vulkan.lunarg.com/sdk/home) and set VULKAN_SDK, or build with VULKAN=0." >&2; exit 1
endif
ifneq ($(and $(VK_ON),$(VK_CROSS)),)
	@mkdir -p $(EB)/vulkan
	@printf 'LIBRARY vulkan-1.dll\nEXPORTS\n$(subst $(SPACE),,$(foreach s,$(VK_DEF),$(s)\n))' > $(EB)/vulkan/vulkan-1.def.new
	@cmp -s $(EB)/vulkan/vulkan-1.def.new $(EB)/vulkan/vulkan-1.def && test -f $(EB)/vulkan/libvulkan-1.a || \
	  { mv $(EB)/vulkan/vulkan-1.def.new $(EB)/vulkan/vulkan-1.def && $(DLLTOOL) -d $(EB)/vulkan/vulkan-1.def -l $(EB)/vulkan/libvulkan-1.a -m i386:x86-64; }
endif
	@echo "$(CMAKE_FLAGS)" | cmp -s - $@ || echo "$(CMAKE_FLAGS)" > $@

$(LLAMA_SRC)/CMakeLists.txt:
	@mkdir -p $(LLAMA_SRC)
	git -C $(LLAMA_SRC) init -q
	git -C $(LLAMA_SRC) fetch -q --depth 1 $(LLAMA_REPO) $(LLAMA_REV)
	git -C $(LLAMA_SRC) checkout -q FETCH_HEAD

$(LB)/CMakeCache.txt: $(LLAMA_SRC)/CMakeLists.txt $(EB)/cmake.flags
	@mkdir -p $(EB)
	@echo "qembed: llama.cpp backend $(if $(VK_ON),vulkan,$(if $(filter Darwin,$(TARGET)),metal,cpu))$(if $(and $(filter auto,$(VULKAN)),$(if $(VK_ON),,1)), (no Vulkan SDK found; VULKAN=1 requires it))"
	cmake -S $(LLAMA_SRC) -B $(LB) $(CMAKE_FLAGS) > $(EB)/configure.log 2>&1 || { tail -20 $(EB)/configure.log; exit 1; }

$(LB)/src/libllama.a: $(LB)/CMakeCache.txt
	cmake --build $(LB) --target llama -j $(JOBS) > $(EB)/build.log 2>&1 || { tail -30 $(EB)/build.log; exit 1; }

$(EB)/qembed.o: qembed.c qembed.h $(LB)/src/libllama.a
	$(CC) $(HARDEN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -c -o $@ $<

$(EB)/libqembed.a: $(EB)/qembed.o $(LB)/src/libllama.a
	@rm -f $@
ifeq ($(TARGET),Darwin)
	libtool -static -o $@ $(EB)/qembed.o $(LLAMA_LIBS) 2>/dev/null
else
	(echo "create $@"; echo "addmod $(EB)/qembed.o"; for l in $(LLAMA_LIBS); do echo "addlib $$l"; done; echo save; echo end) | $(AR) -M
endif

$(BIN)/qembed: qembed-cli.c qembed.h $(EB)/libqembed.a
	@mkdir -p $(dir $@)
	$(CC) $(HARDEN) $(WARN) -o $@ $< $(EB)/libqembed.a $(LDLIBS) $(HARDEN_LD)

$(EB)/asan/qembed: qembed-cli.c qembed.c qembed.h $(LB)/src/libllama.a
	@mkdir -p $(dir $@)
	$(CC) $(SAN) $(WARN) -I$(LLAMA_SRC)/include -I$(LLAMA_SRC)/ggml/include -o $@ qembed-cli.c qembed.c $(LLAMA_LIBS) $(LDLIBS)

$(LBF)/CMakeCache.txt: $(LLAMA_SRC)/CMakeLists.txt
	cmake -S $(LLAMA_SRC) -B $(LBF) $(filter-out -DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON -DGGML_VULKAN=ON,$(CMAKE_FLAGS)) -DGGML_METAL=OFF -DGGML_VULKAN=OFF -DCMAKE_BUILD_TYPE= \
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
	curl -fsSL -o $@.tmp $(MODEL_URL)
	@sum=$$( (shasum -a 256 $@.tmp 2>/dev/null || sha256sum $@.tmp) | cut -d' ' -f1); \
	if [ "$$sum" != "$(MODEL_SHA)" ]; then echo "model sha256 $$sum, expected $(MODEL_SHA)"; rm -f $@.tmp; exit 1; fi
	mv $@.tmp $@

clean:
	rm -rf $(EB) $(BIN)/qembed
