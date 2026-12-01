SHELL := /bin/bash

LIB := libmario-ui.a
SOURCES := $(wildcard src/*.c)
OBJECTS := $(SOURCES:.c=.o)
APP_ROOT := $(abspath ../..)
FREETYPE_INSTALL_DIR := $(APP_ROOT)/usr/freetype-2.13.3-install
LIBPNG_INSTALL_DIR := $(APP_ROOT)/usr/libpng-1.6.59-install
HEADERS := $(wildcard include/gui/*.h)

RIME_SOURCE_ROOT ?= $(APP_ROOT)/usr-cxx/rime-sources
RIME_API_HEADER := $(RIME_SOURCE_ROOT)/librime/src/rime_api.h
ifneq ($(MAKECMDGOALS),clean)
ifeq ($(wildcard $(RIME_API_HEADER)),)
$(error RIME_SOURCE_ROOT must contain librime/src/rime_api.h)
endif
endif
HEADERS += $(RIME_API_HEADER)

OPTIMIZE ?= -O0
CFLAGS := -c -Iinclude -I$(APP_ROOT)/include -I$(FREETYPE_INSTALL_DIR)/include \
	-I$(LIBPNG_INSTALL_DIR)/include -std=gnu11 -Wall -Werror \
	-ggdb $(OPTIMIZE) -fno-omit-frame-pointer -MMD -MP
CFLAGS += -DGUI_PINYIN_USE_RIME -I$(RIME_SOURCE_ROOT)/librime/src
DEPS := $(OBJECTS:.o=.d)

.PHONY: all clean

all: $(LIB)

$(LIB): $(OBJECTS)
	rm -f $@
	ar rcsD $@ $^
	ranlib -D $@

src/%.o: src/%.c $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(LIB) $(OBJECTS) $(DEPS)

-include $(DEPS)
