VIM_VER		:=9.2.0428
VIM_SRC_DIR	:=vim-$(VIM_VER)
VIM_SRC_FILE	:=$(VIM_SRC_DIR).tar.gz
VIM_SRC_URL	:=https://github.com/vim/vim/archive/refs/tags/v$(VIM_VER).tar.gz
VIM_INSTALL_DIR	:=$(ROOT)/$(VIM_SRC_DIR)-install
VIM_PATCH	:=vim.patch

.PHONY build:: build-vim

build-vim: $(VIM_INSTALL_DIR)/.built

src-vim: $(VIM_SRC_DIR)/.prepared

$(VIM_SRC_DIR)/.prepared: $(VIM_SRC_FILE) $(VIM_PATCH)
	$(RM) -r $(VIM_SRC_DIR)
	tar xf $(VIM_SRC_FILE)
	patch --fuzz=0 -d $(VIM_SRC_DIR) -p1 < $(VIM_PATCH)
	touch $@

$(VIM_INSTALL_DIR)/.built: $(VIM_SRC_DIR)/.prepared build-vim.sh vim.mk
	$(RM) -r $(VIM_INSTALL_DIR)
	CC=$(CC) VIM_SRC_DIR=$(VIM_SRC_DIR) VIM_INSTALL_DIR=$(VIM_INSTALL_DIR) ./build-vim.sh
	touch $@

$(VIM_SRC_FILE):
	wget -c --no-check-certificate $(VIM_SRC_URL) -O $(VIM_SRC_FILE)

.PHONY clean:: clean-vim
clean-vim:
	$(RM) -r $(VIM_INSTALL_DIR) $(VIM_SRC_DIR)

.PHONY clean-src:: clean-src-vim
clean-src-vim:
	$(RM) $(VIM_SRC_FILE)
