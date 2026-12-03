BASH_VER		:=5.2.37
BASH_SRC_DIR		:=bash-$(BASH_VER)
BASH_SRC_FILE		:=$(BASH_SRC_DIR).tar.gz
BASH_SRC_URL		:=https://mirrors.kernel.org/gnu/bash/$(BASH_SRC_FILE)
BASH_SRC_SHA256	:=9599b22ecd1d5787ad7d3b7bf0c59f312b3396d1e281175dd1f8a4014da621ff
BASH_INSTALL_DIR	:=$(ROOT)/$(BASH_SRC_DIR)-install

.PHONY build:: build-bash
build-bash: $(BASH_INSTALL_DIR)/bin/bash

$(BASH_INSTALL_DIR)/bin/bash: $(BASH_SRC_DIR)/configure build-bash.sh bash.mk | build-ncurses
	CC=$(CC) BASH_SRC_DIR=$(BASH_SRC_DIR) BASH_INSTALL_DIR=$(BASH_INSTALL_DIR) ./build-bash.sh

$(BASH_SRC_DIR)/configure: bash.patch | $(BASH_SRC_FILE)
	rm -rf $(BASH_SRC_DIR)
	tar xf $(BASH_SRC_FILE)
	patch -d $(BASH_SRC_DIR) -p1 < bash.patch

$(BASH_SRC_FILE):
	curl --fail --location --output $@.tmp $(BASH_SRC_URL)
	printf '%s  %s\n' $(BASH_SRC_SHA256) $@.tmp | sha256sum --check
	mv $@.tmp $@

.PHONY clean:: clean-bash
clean-bash:
	$(RM) -r $(BASH_INSTALL_DIR) $(BASH_SRC_DIR)

.PHONY clean-src:: clean-src-bash
clean-src-bash:
	$(RM) $(BASH_SRC_FILE) $(BASH_SRC_FILE).tmp
