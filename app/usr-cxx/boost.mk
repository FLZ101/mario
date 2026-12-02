BOOST_VER := 1.83.0
BOOST_UPSTREAM_NAME := boost_$(subst .,_,${BOOST_VER})
BOOST_INCLUDE_DIR ?= $(ROOT)/boost-$(BOOST_VER)
BOOST_SRC_FILE := boost-$(BOOST_VER).tar.bz2
BOOST_SRC_URL := https://archives.boost.io/release/$(BOOST_VER)/source/$(BOOST_UPSTREAM_NAME).tar.bz2
BOOST_SHA256 := 6478edfe2f3305127cffe8caf73ea0176c53769f4bf1585be237eb30798c3b8e
BOOST_HEADER := $(BOOST_INCLUDE_DIR)/boost/version.hpp
BOOST_RULES := $(lastword $(MAKEFILE_LIST))

.PHONY:: src-boost clean-src-boost
src-boost: $(BOOST_HEADER)

ifeq ($(wildcard $(BOOST_HEADER)),)
$(BOOST_HEADER): $(BOOST_SRC_FILE) $(BOOST_RULES)
	printf '%s  %s\n' '$(BOOST_SHA256)' "$<" | sha256sum -c -
	$(RM) -r "$(BOOST_INCLUDE_DIR)"
	mkdir -p "$(BOOST_INCLUDE_DIR)"
	tar xf "$<" --strip-components=1 -C "$(BOOST_INCLUDE_DIR)"
	test -f "$@"
	touch "$@"
else
$(BOOST_HEADER): $(BOOST_RULES)
	@grep -q '^#define BOOST_LIB_VERSION "1_83"$$' "$@"
endif

$(BOOST_SRC_FILE):
	curl -fL --retry 3 '$(BOOST_SRC_URL)' -o "$@.tmp"
	printf '%s  %s\n' '$(BOOST_SHA256)' "$@.tmp" | sha256sum -c -
	mv "$@.tmp" "$@"

clean-src:: clean-src-boost
clean-src-boost:
	$(RM) -r "$(BOOST_INCLUDE_DIR)"
	$(RM) "$(BOOST_SRC_FILE)" "$(BOOST_SRC_FILE).tmp"
