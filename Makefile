# MimiBoot-Mu: the kernel's make targets, around mu (MuConfigurator).
#
#   make uno_defconfig          start .config for a board (make help-boards lists them)
#   make menuconfig             the menu (classic-menuconfig, guiconfig: kconfiglib's)
#   make                        build into O (default build/<board>)
#   make savedefconfig olddefconfig check show space layout
#   make matrix BOARDS='nucleo-*' PRESETS=defaults,minimal J=4
#   make test                   the host tests; test-all: every board, QEMU, simavr, CMake too
#
# CONFIG=file picks another config (default .config); O=dir the output folder.

MU      ?= python3 $(CURDIR)/mu
CONFIG  ?= .config
export SLY_CONFIG := $(abspath $(CONFIG))
BOARD   = $(shell $(MU) get BOARD 2>/dev/null)
O       ?= build/$(BOARD)
J       ?= 2

.PHONY: all build menuconfig classic-menuconfig guiconfig savedefconfig olddefconfig check show space layout \
        matrix boards help help-boards test test-all clean distclean
.DEFAULT_GOAL := all

all build: $(CONFIG)
	$(MU) build -o $(O)

%_defconfig:
	$(MU) defconfig $* $(FRAGMENTS)

$(CONFIG):
	@echo "no $(CONFIG): make <board>_defconfig first (make help-boards lists the boards)" >&2; exit 1

menuconfig:
	$(MU) menuconfig

classic-menuconfig:
	$(MU) menuconfig --classic

guiconfig:
	$(MU) guiconfig

savedefconfig olddefconfig check show: $(CONFIG)
	$(MU) $@

space: $(CONFIG)
	$(MU) space -o $(O)

layout: $(CONFIG)
	$(MU) layout

matrix:
	$(MU) matrix $(if $(BOARDS),--boards '$(BOARDS)') $(if $(PRESETS),--presets $(PRESETS)) -j $(J)

boards help-boards:
	$(MU) boards

test:
	python3 tests/all.py --quick

test-all:
	python3 tests/all.py

clean:
	rm -rf build/

distclean: clean
	rm -f .config .config.old defconfig

help:
	@sed -n '1,/^$$/p' $(firstword $(MAKEFILE_LIST)) | sed 's/^# \{0,1\}//'
