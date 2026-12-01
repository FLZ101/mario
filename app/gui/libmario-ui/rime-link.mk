RIME_BUILD_ROOT ?= $(ROOT)/usr-cxx/rime-build
RIME_SOURCE_ROOT ?= $(ROOT)/usr-cxx/rime-sources
ifneq ($(MAKECMDGOALS),clean)
ifeq ($(RIME_BUILD_ROOT),)
$(error RIME_BUILD_ROOT must name a completed app/usr-cxx build-rime target)
endif
ifeq ($(RIME_SOURCE_ROOT),)
$(error RIME_SOURCE_ROOT must name the pinned librime source tree)
endif

RIME_PREFIX := $(RIME_BUILD_ROOT)/prefix
RIME_API_HEADER := $(RIME_SOURCE_ROOT)/librime/src/rime_api.h
RIME_ARCHIVES := $(RIME_BUILD_ROOT)/librime/lib/librime.a \
	$(RIME_PREFIX)/lib/libyaml-cpp.a $(RIME_PREFIX)/lib/libleveldb.a \
	$(RIME_PREFIX)/lib/libmarisa.a $(RIME_PREFIX)/lib/libopencc.a

ifeq ($(wildcard $(RIME_API_HEADER)),)
$(error RIME_SOURCE_ROOT must contain librime/src/rime_api.h)
endif
endif

CFLAGS += -DGUI_PINYIN_USE_RIME -I$(RIME_SOURCE_ROOT)/librime/src
override LD := $(ROOT)/../util/mario-musl-c++
LDFLAGS += -Wl,--start-group $(RIME_ARCHIVES) -Wl,--end-group -pthread
$(EXE): $(RIME_ARCHIVES)
