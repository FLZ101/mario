SUBDIRS	:= $(patsubst %/main.c,%, $(wildcard example/*/main.c))
SUBDIRS	+= $(patsubst %/main.c,%, $(wildcard system/*/main.c))
SUBDIRS	+= $(patsubst %/main.c,%, $(wildcard test/*/main.c))
SUBDIRS	+= $(patsubst %/main.c,%, $(wildcard test/musl/*/main.c))
SUBDIRS	+= $(patsubst %/main.c,%, $(wildcard gui/desktop/*/main.c))
CXX_TESTS := $(patsubst %/main.cpp,%,$(wildcard test-cxx/*/main.cpp))

SHELL := /bin/bash

.PHONY: all example cxx gui usr rime rime-sources check
.PHONY: clean clean-example clean-cxx clean-gui clean-usr

ROOT := $(shell pwd)
export ROOT
RIME_SOURCE_ROOT ?= $(ROOT)/usr-cxx/rime-sources
RIME_BUILD_ROOT ?= $(ROOT)/usr-cxx/rime-build
BOOST_INCLUDE_DIR ?= $(ROOT)/usr-cxx/boost-1.83.0
export RIME_SOURCE_ROOT RIME_BUILD_ROOT BOOST_INCLUDE_DIR
OPTIMIZE ?= -O0
export OPTIMIZE

unexport SMP BOOT_ENTRY

all: example cxx | check

example: usr gui rime
	@set -e ; for x in $(SUBDIRS) ; do $(MAKE) all -C $$x -f $(ROOT)/Makefile.in; done

cxx: usr gui rime
	$(MAKE) -C usr-cxx build
	@set -e; for test in $(CXX_TESTS); do $(MAKE) all -C "$$test" -f "$(ROOT)/Makefile.cxx.in"; done

rime: usr
	$(MAKE) -C usr-cxx build-rime

clean: clean-example clean-cxx clean-gui

clean-example:
	@set -e ; for x in $(SUBDIRS) ; do $(MAKE) clean -C $$x -f $(ROOT)/Makefile.in; done

clean-cxx:
	$(MAKE) -C usr-cxx clean
	@set -e; for test in $(CXX_TESTS); do $(MAKE) clean -C "$$test" -f "$(ROOT)/Makefile.cxx.in"; done

gui: rime-sources
	$(MAKE) -C gui/libmario-ui

clean-gui:
	$(MAKE) -C gui/libmario-ui clean

check:
	@$(CC) --mario-verify
	@$(LD) --mario-verify

usr: rime-sources
	$(MAKE) -C usr

rime-sources:
	$(MAKE) -C usr-cxx fetch-rime-sources

clean-usr:
	$(MAKE) -C usr clean
