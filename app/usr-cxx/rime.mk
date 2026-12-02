RIME_SOURCE_ROOT ?= $(ROOT)/rime-sources
RIME_BUILD_ROOT ?= $(ROOT)/rime-build
RIME_PREFIX := $(RIME_BUILD_ROOT)/prefix
RIME_ARCHIVES := $(RIME_BUILD_ROOT)/librime/lib/librime.a \
	$(RIME_PREFIX)/lib/libyaml-cpp.a $(RIME_PREFIX)/lib/libleveldb.a \
	$(RIME_PREFIX)/lib/libmarisa.a $(RIME_PREFIX)/lib/libopencc.a
RIME_PROBE := $(RIME_BUILD_ROOT)/rime-probe
RIME_OUTPUTS := $(RIME_ARCHIVES) $(RIME_PROBE)
RIME_TOOLCHAIN := $(abspath $(ROOT)/../usr/cxx/build/.toolchain-stamp)
RIME_BUILD_SOURCE_GIT_DIRS := \
	$(RIME_SOURCE_ROOT)/librime \
	$(RIME_SOURCE_ROOT)/src/yaml-cpp-0.8.0 \
	$(RIME_SOURCE_ROOT)/src/leveldb-1.23 \
	$(RIME_SOURCE_ROOT)/src/marisa-trie-0.2.6 \
	$(RIME_SOURCE_ROOT)/src/OpenCC-ver.1.1.7
RIME_BUILD_SOURCE_GIT_FILES := \
	$(addsuffix /.git/mario-pinned,$(RIME_BUILD_SOURCE_GIT_DIRS)) \
	$(wildcard $(addsuffix /.git/HEAD,$(RIME_BUILD_SOURCE_GIT_DIRS)) \
		$(addsuffix /.git/index,$(RIME_BUILD_SOURCE_GIT_DIRS)))
RIME_SOURCE_MARKERS := $(addsuffix /.git/mario-pinned,$(RIME_BUILD_SOURCE_GIT_DIRS))
RIME_SOURCE_RULES := build-rime.sh
RIME_BUILD_RULES := build-rime.sh ime/rime-mapped-file-create.patch

define RIME_SOURCE_RULE
$(1)/.git/mario-pinned: $(RIME_SOURCE_RULES)
	@if [[ ! -d "$(1)/.git" ]]; then \
		$(RM) -r "$(1)"; \
		mkdir -p "$(dir $(1))"; \
		git clone --filter=blob:none --no-checkout "$(2)" "$(1)"; \
	fi
	git -C "$(1)" checkout --detach "$(3)"
	test "$$$$(git -C "$(1)" rev-parse HEAD)" = "$(3)"
	touch "$$@"
endef

$(eval $(call RIME_SOURCE_RULE,$(RIME_SOURCE_ROOT)/librime,https://github.com/rime/librime.git,492eec0fb6201fa0cf07fe0efd817398392525aa))
$(eval $(call RIME_SOURCE_RULE,$(RIME_SOURCE_ROOT)/src/yaml-cpp-0.8.0,https://github.com/jbeder/yaml-cpp.git,f7320141120f720aecc4c32be25586e7da9eb978))
$(eval $(call RIME_SOURCE_RULE,$(RIME_SOURCE_ROOT)/src/leveldb-1.23,https://github.com/google/leveldb.git,99b3c03b3284f5886f9ef9a4ef703d57373e61be))
$(eval $(call RIME_SOURCE_RULE,$(RIME_SOURCE_ROOT)/src/marisa-trie-0.2.6,https://github.com/s-yata/marisa-trie.git,e54f296bb52d16693931c8b963744931ef1e37f7))
$(eval $(call RIME_SOURCE_RULE,$(RIME_SOURCE_ROOT)/src/OpenCC-ver.1.1.7,https://github.com/BYVoid/OpenCC.git,e5d6c5f1b78e28a5797e7ad3ede3513314e544b7))

.PHONY:: fetch-rime-sources build-rime clean-rime clean-src-rime
fetch-rime-sources: $(RIME_SOURCE_MARKERS)
build:: build-rime
build-rime: $(RIME_OUTPUTS)

$(RIME_OUTPUTS) &: $(RIME_BUILD_RULES) $(RIME_TOOLCHAIN) $(CC) $(CXX) \
		$(RIME_BUILD_SOURCE_GIT_FILES) $(BOOST_HEADER) \
		ime/rime_probe.c
	CC="$(CC)" CXX="$(CXX)" JOBS="$(JOBS)" \
		RIME_SOURCE_ROOT="$(RIME_SOURCE_ROOT)" \
		RIME_BUILD_ROOT="$(RIME_BUILD_ROOT)" \
		BOOST_INCLUDE_DIR="$(BOOST_INCLUDE_DIR)" ./build-rime.sh

clean:: clean-rime
clean-rime:
	$(RM) -r "$(RIME_BUILD_ROOT)"

clean-src:: clean-src-rime
clean-src-rime:
	$(RM) -r "$(RIME_SOURCE_ROOT)"
