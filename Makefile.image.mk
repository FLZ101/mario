MAKEOVERRIDES :=

SHELL := /bin/bash
export SHELL

ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
RD_DIR := $(ROOT)/rd
QEMU_DIR := $(ROOT)/qemu

CC	:= $(ROOT)/util/cc
export CC
LD	:= $(ROOT)/util/ld
export LD

.PHONY: all clean rd rd-gtk image image-vbe image-vbe-1080p image-text image-gtk \
	clean-rd clean-image

all: image

clean: clean-image clean-rd

rd:
	$(MAKE) -C $(RD_DIR)

rd-gtk:
	$(MAKE) -C $(RD_DIR) rdx-gtk

image: rd
	$(MAKE) -C $(QEMU_DIR) image

image-vbe: rd
	$(MAKE) -C $(QEMU_DIR) image-vbe

image-vbe-1080p: rd
	$(MAKE) -C $(QEMU_DIR) image-vbe-1080p

image-text: rd
	$(MAKE) -C $(QEMU_DIR) image-text

image-gtk: rd-gtk
	$(MAKE) -C $(QEMU_DIR) image-gtk

clean-rd:
	$(MAKE) clean -C $(RD_DIR)

clean-image:
	$(MAKE) clean -C $(QEMU_DIR)
