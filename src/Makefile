SHELL := /bin/bash

RM	:=rm -f
BUILD_DIR ?= .
OPTIMIZE ?= -O0
AUTO_VAR_INIT ?= 1
KMALLOC_DEBUG ?= 1
PAGE_ALLOC_DEBUG ?= 1
STACK_PROTECTOR ?= 1
UBSAN ?= 0
KMALLOC_SELF_TEST ?= 0
PAGE_ALLOC_SELF_TEST ?= 0
STACK_PROTECTOR_SELF_TEST ?= 0
UBSAN_SELF_TEST ?= 0
FB_WRITE_GENERATION_SELF_TEST ?= 0
FB_WRITE_CHUNK_SELF_TEST ?= 0
FB_TRANSITION_RACE_SELF_TEST ?= 0
FBCON_START_FAILURE_SELF_TEST ?= 0
NASM	:=nasm
MAKE	:=make -R

STRIP	:=strip
NM	:=nm
OBJDUMP	:=objdump

ifeq ($(BUILD_DIR),.)
OBJ_PREFIX :=
INCLUDE	:=-I include
else
OBJ_PREFIX := $(BUILD_DIR)/
INCLUDE	:=-I $(BUILD_DIR)/include -I include
endif

CFLAGS	:=-c -D__KERNEL__ $(INCLUDE) \
	-std=gnu11 -Wall -Werror \
	-mgeneral-regs-only \
	-ggdb $(OPTIMIZE) -fno-omit-frame-pointer \
	-MMD -MP

WARN_FLAGS ?= -Wmaybe-uninitialized -Warray-bounds=2 -Wstringop-overflow=4
CFLAGS += $(WARN_FLAGS)

ifeq ($(AUTO_VAR_INIT),1)
CFLAGS	+= -ftrivial-auto-var-init=pattern
endif
ifeq ($(KMALLOC_DEBUG),1)
CFLAGS	+= -DCONFIG_KMALLOC_DEBUG
endif
ifeq ($(PAGE_ALLOC_DEBUG),1)
CFLAGS	+= -DCONFIG_PAGE_ALLOC_DEBUG
endif
ifeq ($(UBSAN),1)
UBSAN_FLAGS ?= -fsanitize=bounds,object-size,pointer-overflow,shift
UBSAN_FLAGS += -fno-sanitize-recover=undefined
CFLAGS	+= $(UBSAN_FLAGS) -DCONFIG_UBSAN
endif
ifeq ($(KMALLOC_SELF_TEST),1)
CFLAGS	+= -DCONFIG_KMALLOC_SELF_TEST
endif
ifeq ($(PAGE_ALLOC_SELF_TEST),1)
CFLAGS	+= -DCONFIG_PAGE_ALLOC_SELF_TEST
endif
ifeq ($(STACK_PROTECTOR_SELF_TEST),1)
CFLAGS	+= -DCONFIG_STACK_PROTECTOR_SELF_TEST
endif
ifeq ($(UBSAN_SELF_TEST),1)
CFLAGS	+= -DCONFIG_UBSAN_SELF_TEST
endif
ifeq ($(FB_WRITE_GENERATION_SELF_TEST),1)
CFLAGS	+= -DCONFIG_FB_WRITE_GENERATION_SELF_TEST
endif
ifeq ($(FB_WRITE_CHUNK_SELF_TEST),1)
CFLAGS	+= -DCONFIG_FB_WRITE_CHUNK_SELF_TEST
endif
ifeq ($(FB_TRANSITION_RACE_SELF_TEST),1)
CFLAGS	+= -DCONFIG_FB_TRANSITION_RACE_SELF_TEST
endif
ifeq ($(FBCON_START_FAILURE_SELF_TEST),1)
CFLAGS	+= -DCONFIG_FBCON_START_FAILURE_SELF_TEST
endif
ANALYZE ?= 0
ifeq ($(ANALYZE),1)
# -fanalyzer is an opt-in diagnostics pass; keep findings visible instead of
# letting them abort the reviewable build.
CFLAGS	+= -fanalyzer -Wno-error=analyzer-too-complex -Wno-error
endif
LDFLAGS	:=-T kernel.ld

.PHONY:	all clean FORCE

GIT_COMMIT := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)

MESSAGE := $(shell $(CC) --mario-verify 2>&1)
ifneq ($(MESSAGE),)
  $(error Not a compiler for mario)
endif
MESSAGE := $(shell $(LD) --mario-verify 2>&1)
ifneq ($(MESSAGE),)
  $(error Not a linker for mario)
endif

REL_OBJS :=$(addsuffix .o,$(basename $(wildcard */*.[Sc])))
REL_OBJS +=$(addsuffix .o,$(basename $(wildcard */*/*.[Sc])))
# make kernel/start.o the first object file
REL_OBJS :=$(filter-out start.o kernel/start.o,$(REL_OBJS))
REL_OBJS :=kernel/start.o $(REL_OBJS)
REL_OBJS +=kernel/smp_trampoline.o

OBJS	:=$(addprefix $(OBJ_PREFIX),$(REL_OBJS))
DEPS	:=$(patsubst %.o,%.d,$(OBJS))
LWIP_LIB := ../lwip/build/liblwip.a

BUILD_INFO_H := $(OBJ_PREFIX)include/build_info.h
BOOT_BIN := $(OBJ_PREFIX)boot/boot.bin
BOOT_LST := $(OBJ_PREFIX)boot/boot.lst
KERNEL_EXE := $(OBJ_PREFIX)kernel/kernel.exe

all: $(BOOT_BIN) $(KERNEL_EXE)

$(OBJ_PREFIX)net/%.o: CFLAGS += -I net/include -I ../lwip/src/include

$(OBJS): | $(BUILD_INFO_H)

$(BUILD_INFO_H): FORCE
	@mkdir -p $(dir $@)
	@printf '#ifndef _BUILD_INFO_H\n#define _BUILD_INFO_H\n\n#define MARIO_BUILD_COMMIT "-g%s"\n\n#endif\n' '$(GIT_COMMIT)' > $@.tmp
	@if [ -f $@ ] && [ "$$(< $@)" = "$$(< $@.tmp)" ]; then \
		rm -f $@.tmp; \
	else \
		mv $@.tmp $@; \
	fi

clean:
	$(RM) $(OBJS)
	$(RM) $(DEPS)
	$(RM) $(BUILD_INFO_H)
	$(RM) $(BOOT_BIN) $(BOOT_LST) $(KERNEL_EXE)

-include $(DEPS)

$(OBJ_PREFIX)%.bin: %.asm
	@mkdir -p $(dir $@)
	@$(NASM) -f bin -l $(OBJ_PREFIX)$*.lst -o $@ $<
	@echo $@

$(KERNEL_EXE): $(OBJS) $(LWIP_LIB)
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $^

$(OBJ_PREFIX)%.o: %.S
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -D__ASSEMBLY__ -o $@ $<
	@echo $@

$(OBJ_PREFIX)%.o: %.asm
	@mkdir -p $(dir $@)
	@$(NASM) -f elf32 -o $@ $<
	@echo $@

$(OBJ_PREFIX)%.o: %.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -o $@ $<
	@echo $@
