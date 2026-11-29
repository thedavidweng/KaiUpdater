.SUFFIXES:

TARGET		:=	KaiUpdater
APP_TITLE	:=	KaiUpdater
APP_AUTHOR	:=	thedavidweng
APP_VERSION	:=	0.1.0
ICON		:=	assets/icon.jpg

BUILD		:=	build
HOST_BUILD	:=	build-host
DIST_DIR	:=	dist/sd/switch/$(TARGET)
DIST_NRO	:=	$(DIST_DIR)/$(TARGET).nro
DOCKER_IMAGE	:=	kaiupdater-toolchain:20261127

HOST_CC		?=	cc
HOST_CXX	?=	c++
LIBZIP_SOURCE	:=	third_party/libzip-1.12.1.tar.xz
LIBZIP_PATCH	:=	third_party/libzip-contract-limits.patch
ZIP_ENTRY_LIMIT	:=	256
LIBZIP_OPTIONS	:=	-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
			-DBUILD_TOOLS=OFF -DBUILD_REGRESS=OFF -DBUILD_EXAMPLES=OFF \
			-DBUILD_DOC=OFF -DBUILD_OSSFUZZ=OFF -DENABLE_FDOPEN=OFF \
			-DENABLE_COMMONCRYPTO=OFF -DENABLE_GNUTLS=OFF -DENABLE_OPENSSL=OFF \
			-DENABLE_WINDOWS_CRYPTO=OFF -DENABLE_BZIP2=OFF -DENABLE_LZMA=OFF -DENABLE_ZSTD=OFF
HOST_CFLAGS	:=	-Wall -Wextra -Werror -O2
HOST_CXXFLAGS	:=	-std=c++20 -Wall -Wextra -Werror -pedantic -O2

SOURCES		:=	src/core src/platform src/ui src third_party/yyjson
INCLUDES	:=	include src third_party/yyjson

#---------------------------------------------------------------------------------
# Top-level invocation vs. devkitPro $(BUILD) sub-make invocation
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

.PHONY: all switch2 host-test host-test-sanitizers test docker-image docker-build audit release clean clean-host
.PHONY: nro-inspect host-test-native self-update-probe

ifeq ($(strip $(DEVKITPRO)),)
all: host-test
else
all: switch2
endif

CORE_SRCS := $(wildcard src/core/*.cpp)
TEST_SRCS := $(wildcard tests/test_*.cpp)
YYJSON_OBJ := $(HOST_BUILD)/yyjson.o
HOST_CATALOG_HEADER := $(HOST_BUILD)/catalog_json.h
HOST_CATALOG_FLAGS := -I$(HOST_BUILD) -DKAIUPDATER_HOST_EMBEDDED_CATALOG=1
NRO_INSPECT_SRCS := tools/nro-inspect/main.cpp src/core/nro_parser.cpp src/core/sha256.cpp

nro-inspect: $(HOST_BUILD)/nro-inspect

$(HOST_BUILD)/nro-inspect: $(NRO_INSPECT_SRCS) include/kaiupdater/nro_parser.hpp include/kaiupdater/sha256.hpp $(YYJSON_OBJ) Makefile
	$(HOST_CXX) $(HOST_CXXFLAGS) -Iinclude -Ithird_party/yyjson $(NRO_INSPECT_SRCS) $(YYJSON_OBJ) -o $@

$(YYJSON_OBJ): third_party/yyjson/yyjson.c third_party/yyjson/yyjson.h Makefile
	@mkdir -p $(HOST_BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -Wno-unused-const-variable -c third_party/yyjson/yyjson.c -o $(YYJSON_OBJ)

host-test: host-test-native
	python3 -m tools.catalog.schema_validator --check-repo-files --catalog catalog/v1/catalog.json
	python3 -m unittest discover -s tests -p 'test_*.py'

$(HOST_CATALOG_HEADER): catalog/v1/catalog.json Makefile
	@mkdir -p $(HOST_BUILD)
	@python3 -c 'from pathlib import Path; import sys; \
	data = Path(sys.argv[1]).read_bytes(); \
	header = "#pragma once\n#include <cstddef>\nstatic const unsigned char catalog_json[] = {\n"; \
	rows = ",\n".join(", ".join(map(str, data[i:i+16])) for i in range(0, len(data), 16)); \
	Path(sys.argv[2]).write_text(header + rows + "\n};\nstatic const std::size_t catalog_json_size = sizeof(catalog_json);\n")' $< $@

HOST_JOBS ?= 4
HOST_LIBZIP := $(HOST_BUILD)/libzip/lib/libzip.a
ASAN_LIBZIP := $(HOST_BUILD)/libzip-asan/lib/libzip.a
TSAN_LIBZIP := $(HOST_BUILD)/libzip-tsan/lib/libzip.a
SWITCH_LIBZIP := $(BUILD)/libzip/lib/libzip.a

# Extract the pinned release offline and use upstream's own CMake configuration.
$(BUILD)/libzip-src/CMakeLists.txt $(HOST_BUILD)/libzip-src/CMakeLists.txt: $(LIBZIP_SOURCE) $(LIBZIP_PATCH)
	rm -rf $(@D)
	mkdir -p $(@D)
	tar -xf $(LIBZIP_SOURCE) -C $(@D) --strip-components=1
	patch -s -d $(@D) -p1 < $(LIBZIP_PATCH)
	touch $@

$(HOST_LIBZIP) $(ASAN_LIBZIP) $(TSAN_LIBZIP): $(HOST_BUILD)/libzip-src/CMakeLists.txt Makefile
	cmake -S $(<D) -B $(dir $(@D)) $(LIBZIP_OPTIONS) -DCMAKE_C_COMPILER=$(HOST_CC) -DCMAKE_C_FLAGS="-DKAIUPDATER_ZIP_ENTRY_LIMIT=$(ZIP_ENTRY_LIMIT) $(ZIP_CFLAGS)"
	cmake --build $(dir $(@D)) --parallel $(HOST_JOBS)

$(ASAN_LIBZIP): ZIP_CFLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer
$(TSAN_LIBZIP): ZIP_CFLAGS := -fsanitize=thread -fno-omit-frame-pointer

$(SWITCH_LIBZIP): $(BUILD)/libzip-src/CMakeLists.txt Makefile
	cmake -S $(<D) -B $(dir $(@D)) $(LIBZIP_OPTIONS) -DCMAKE_TOOLCHAIN_FILE=$(DEVKITPRO)/libounce/cmake/Switch2.cmake \
		-DCMAKE_C_FLAGS="-DKAIUPDATER_ZIP_ENTRY_LIMIT=$(ZIP_ENTRY_LIMIT)"
	cmake --build $(dir $(@D)) --parallel $(HOST_JOBS)

HOST_LIBZIP_INCLUDES := -isystem $(HOST_BUILD)/libzip-src/lib -isystem $(HOST_BUILD)/libzip

host-test-native: nro-inspect $(HOST_CATALOG_HEADER) $(HOST_LIBZIP)
	@mkdir -p $(HOST_BUILD)/objs
	@pids=""; jobs=0; for src in $(CORE_SRCS); do \
		obj=$(HOST_BUILD)/objs/$$(basename $$src .cpp).o; \
		$(HOST_CXX) $(HOST_CXXFLAGS) -Iinclude -Ithird_party/yyjson $(HOST_CATALOG_FLAGS) $(HOST_LIBZIP_INCLUDES) -c $$src -o $$obj & pids="$$pids $$!"; jobs=$$((jobs + 1)); \
		if [ $$jobs -ge $(HOST_JOBS) ]; then for p in $$pids; do wait $$p || exit 1; done; pids=""; jobs=0; fi; \
	done; for p in $$pids; do wait $$p || exit 1; done
	@pids=""; jobs=0; for test_src in $(TEST_SRCS); do \
		bin=$(HOST_BUILD)/$$(basename $$test_src .cpp); \
		echo "[host-test] Building $$bin"; \
		$(HOST_CXX) $(HOST_CXXFLAGS) -Iinclude -Ithird_party/yyjson $$test_src $(HOST_BUILD)/objs/*.o $(YYJSON_OBJ) $(HOST_LIBZIP) -lz -pthread -o $$bin & pids="$$pids $$!"; jobs=$$((jobs + 1)); \
		if [ $$jobs -ge $(HOST_JOBS) ]; then for p in $$pids; do wait $$p || exit 1; done; pids=""; jobs=0; fi; \
	done; for p in $$pids; do wait $$p || exit 1; done
	@for test_src in $(TEST_SRCS); do \
		bin=$(HOST_BUILD)/$$(basename $$test_src .cpp); \
		echo "[host-test] Running $$bin"; \
		$$bin || exit 1; \
	done
	python3 tests/test_nro_inspect.py $(HOST_BUILD)/nro-inspect

host-test-sanitizers: $(HOST_CATALOG_HEADER) $(ASAN_LIBZIP) $(TSAN_LIBZIP)
	@mkdir -p $(HOST_BUILD)/objs_asan $(HOST_BUILD)/objs_tsan
	$(HOST_CC) $(HOST_CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Wno-unused-const-variable -c third_party/yyjson/yyjson.c -o $(HOST_BUILD)/yyjson_asan.o
	@pids=""; jobs=0; for src in $(CORE_SRCS); do \
		obj=$(HOST_BUILD)/objs_asan/$$(basename $$src .cpp).o; \
		$(HOST_CXX) $(HOST_CXXFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Ithird_party/yyjson $(HOST_CATALOG_FLAGS) -isystem $(HOST_BUILD)/libzip-src/lib -isystem $(HOST_BUILD)/libzip-asan -c $$src -o $$obj & pids="$$pids $$!"; jobs=$$((jobs + 1)); \
		if [ $$jobs -ge $(HOST_JOBS) ]; then for p in $$pids; do wait $$p || exit 1; done; pids=""; jobs=0; fi; \
	done; for p in $$pids; do wait $$p || exit 1; done
	@pids=""; jobs=0; for test_src in $(TEST_SRCS); do \
		bin=$(HOST_BUILD)/$$(basename $$test_src .cpp)_asan; \
		echo "[asan+ubsan] Building $$bin"; \
		$(HOST_CXX) $(HOST_CXXFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude -Ithird_party/yyjson $$test_src $(HOST_BUILD)/objs_asan/*.o $(HOST_BUILD)/yyjson_asan.o $(ASAN_LIBZIP) -lz -pthread -o $$bin & pids="$$pids $$!"; jobs=$$((jobs + 1)); \
		if [ $$jobs -ge $(HOST_JOBS) ]; then for p in $$pids; do wait $$p || exit 1; done; pids=""; jobs=0; fi; \
	done; for p in $$pids; do wait $$p || exit 1; done
	@for test_src in $(TEST_SRCS); do \
		bin=$(HOST_BUILD)/$$(basename $$test_src .cpp)_asan; \
		echo "[asan+ubsan] Running $$bin"; \
		$$bin || exit 1; \
	done
	$(HOST_CC) $(HOST_CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer -Wno-unused-const-variable -c third_party/yyjson/yyjson.c -o $(HOST_BUILD)/yyjson_tsan.o
	@pids=""; jobs=0; for src in $(CORE_SRCS); do \
		obj=$(HOST_BUILD)/objs_tsan/$$(basename $$src .cpp).o; \
		$(HOST_CXX) $(HOST_CXXFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer -Iinclude -Ithird_party/yyjson $(HOST_CATALOG_FLAGS) -isystem $(HOST_BUILD)/libzip-src/lib -isystem $(HOST_BUILD)/libzip-tsan -c $$src -o $$obj & pids="$$pids $$!"; jobs=$$((jobs + 1)); \
		if [ $$jobs -ge $(HOST_JOBS) ]; then for p in $$pids; do wait $$p || exit 1; done; pids=""; jobs=0; fi; \
	done; for p in $$pids; do wait $$p || exit 1; done
	@for test_src in tests/test_updater_shell.cpp tests/test_lifecycle.cpp; do \
		if [ -f "$$test_src" ]; then \
			bin=$(HOST_BUILD)/$$(basename $$test_src .cpp)_tsan; \
			echo "[tsan] Building & Running $$bin"; \
			$(HOST_CXX) $(HOST_CXXFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer -Iinclude -Ithird_party/yyjson $$test_src $(HOST_BUILD)/objs_tsan/*.o $(HOST_BUILD)/yyjson_tsan.o $(TSAN_LIBZIP) -lz -pthread -o $$bin || exit 1; \
			$$bin || exit 1; \
		fi; \
	done

test: host-test

docker-image:
	docker build -t $(DOCKER_IMAGE) .

docker-build: docker-image
	docker run --rm --user "$$(id -u):$$(id -g)" -v "$(CURDIR):/work" -w /work $(DOCKER_IMAGE) \
		bash -lc 'make clean && make switch2 && ./scripts/audit-artifacts.sh'

audit:
	./scripts/audit-artifacts.sh

# Keep this fixture out of the release build and SD archive.
self-update-probe:
	$(MAKE) switch2 BUILD=build-self-update-probe-a TARGET=Probe \
		APP_TITLE="KaiUpdater Self-Update Probe" APP_VERSION=0.0.1 \
		SOURCES="$(filter-out src,$(SOURCES)) tools/self-update-probe" \
		DIST_DIR=dist/self-update-probe/switch/KaiUpdaterProbe/switch
	$(MAKE) switch2 BUILD=build-self-update-probe-b TARGET=Probe \
		APP_TITLE="KaiUpdater Self-Update Probe" APP_VERSION=0.0.2 \
		SOURCES="$(filter-out src,$(SOURCES)) tools/self-update-probe" \
		DIST_DIR=dist/self-update-probe/switch/KaiUpdaterProbe \
		DIST_NRO=dist/self-update-probe/switch/KaiUpdaterProbe/replacement.bin
	cp dist/self-update-probe/switch/KaiUpdaterProbe/switch/Probe.nro dist/self-update-probe/switch/KaiUpdaterProbeRecovery.nro
	cd dist/self-update-probe/switch/KaiUpdaterProbe && sha256sum replacement.bin > SHA256SUMS

release:
	./scripts/package-release.sh

switch2:
ifeq ($(strip $(DEVKITPRO)),)
	$(error "DEVKITPRO is not set. Run 'make docker-build' on host or build inside the toolchain container.")
else
switch2: $(SWITCH_LIBZIP)
endif
	@mkdir -p $(BUILD) $(DIST_DIR)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
	@cp -f $(BUILD)/$(TARGET).nro $(DIST_NRO)
	@echo "staged ... $(DIST_NRO)"

clean-host:
	@rm -rf $(HOST_BUILD)

clean: clean-host
	@rm -rf $(BUILD) build-self-update-probe-a build-self-update-probe-b dist

else
#---------------------------------------------------------------------------------
# Sub-make executed inside $(BUILD) with DEVKITPRO set
#---------------------------------------------------------------------------------
TOPDIR		:=	$(patsubst %/,%,$(dir $(CURDIR)))
export APP_ICON	:=	$(TOPDIR)/$(ICON)
include $(DEVKITPRO)/libounce/switch2_rules

ARCH		:=	$(SWITCH2_CPU) -mtp=soft -fPIE

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export VPATH	:=	$(foreach dir,$(SOURCES),$(TOPDIR)/$(dir)) $(TOPDIR)/assets/fonts $(TOPDIR)/catalog/v1
export DEPSDIR	:=	$(CURDIR)

CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(TOPDIR)/$(dir)/*.cpp)))
CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(TOPDIR)/$(dir)/*.c)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(TOPDIR)/$(dir)/*.s)))
TTFFILES	:=	$(notdir $(wildcard $(TOPDIR)/assets/fonts/*.ttf))

export LD	:=	$(CXX)
export OFILES_BIN	:=	$(TTFFILES:.ttf=.ttf.o) catalog.json.o
export OFILES_SRC	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES	:=	$(OFILES_BIN) $(OFILES_SRC)
export HFILES_TTF	:=	$(TTFFILES:.ttf=_ttf.h)

LIBDIRS		:=	$(PORTLIBS) $(LIBNX)
export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(TOPDIR)/$(dir)) \
			-isystem $(CURDIR)/libzip-src/lib -isystem $(CURDIR)/libzip \
			-isystem $(PORTLIBS)/include/freetype2 \
			-isystem $(PORTLIBS)/include/harfbuzz \
			$(foreach dir,$(LIBDIRS),-isystem $(dir)/include) \
			-I$(CURDIR)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export CFLAGS	:=	-g -Wall -Wextra -Werror -O2 -ffunction-sections \
			$(ARCH) $(INCLUDE) -D__SWITCH__ -D__SWITCH2__ -DCURL_STATICLIB
export CXXFLAGS	:=	$(CFLAGS) -std=c++20 -fno-exceptions -fno-rtti
export ASFLAGS	:=	-g $(ARCH)
export LDFLAGS	=	-specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(CURDIR)/$(TARGET).map \
			-Wl,-u,catalog_json
export LIBS	:=	-L$(CURDIR)/libzip/lib -lzip -lcurl -lfreetype -lharfbuzz -lpng16 -lbz2 -lz -lturbojpeg -lm -lnx

export NROFLAGS	+=	--icon=$(APP_ICON) --nacp=$(CURDIR)/$(TARGET).nacp

DEPENDS		:=	$(OFILES_SRC:.o=.d)

.PHONY: all
all: $(OUTPUT).nro

$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp

$(OUTPUT).elf: $(OFILES)

zip_nro_extractor.o: libzip/lib/libzip.a

yyjson.o: CFLAGS += -Wno-unused-const-variable

probe_main.o: CXXFLAGS += -DKAIUPDATER_SELF_UPDATE_PROBE_VERSION='"$(APP_VERSION)"'

$(OFILES_SRC): $(HFILES_TTF) catalog_json.h

%.ttf.o %_ttf.h: %.ttf
	@echo $(notdir $<)
	@(bin2s -a 4 -H $*_ttf.h $<; printf '\n') | $(AS) -o $*.ttf.o

# bin2s exposes the size as a C constant. Also publish it in the ELF symbol table.
%.json.o %_json.h: %.json
	@echo $(notdir $<)
	@(bin2s -a 4 -H $*_json.h $< && \
		printf '\n.global %s_json_size\n.set %s_json_size, %s_json_end - %s_json\n' $* $* $* $*) | $(AS) -o $*.json.o

-include $(DEPENDS)

endif
