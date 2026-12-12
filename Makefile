# Device parameters
DEVICE ?= tanmatsu
PORT ?= /dev/ttyACM0

# App parameters, as the launcher and the app repository know it
APP_SLUG ?= nl.ranzbak.c64
APP_TITLE ?= Commodore 64 emulator
APP_REVISION ?= 0

# Build parameters. Each device gets its own build folder and its own
# generated sdkconfig, so a config left over from another device or another
# branch cannot pin values the sdkconfigs/ fragments no longer set.
#
# RELEASE=1 leaves out the debugging aids (C64_RELEASE in the code: the
# autorun.txt test mode), in a build folder of its own. Build what goes to
# the app repository that way.
RELEASE ?= 0
ifeq ($(RELEASE), 1)
VARIANT := -release
endif
IDF_VERSION ?= v6.0.2
BUILD ?= build/$(DEVICE)$(VARIANT)
SDKCONFIG ?= sdkconfig_$(DEVICE)$(VARIANT)

# SDK: a .IDF_PATH file, then ./esp-idf, then an EIM install
IDF_PATH ?= $(shell cat .IDF_PATH 2>/dev/null || test -d `pwd`/esp-idf && echo `pwd`/esp-idf || echo '$(HOME)/.espressif/$(IDF_VERSION)/esp-idf')
IDF_TOOLS_PATH ?= $(shell cat .IDF_TOOLS_PATH 2>/dev/null || test -d `pwd`/esp-idf-tools && echo `pwd`/esp-idf-tools || echo '$(HOME)/.espressif/tools')
IDF_SOURCE ?= $(shell cat .IDF_PATH 2>/dev/null && echo '$(IDF_PATH)/export.sh' || test -d `pwd`/esp-idf && echo '$(IDF_PATH)/export.sh' || echo '$(HOME)/.espressif/tools/activate_idf_$(IDF_VERSION).sh')
IDF_EXPORT_QUIET ?= 1
IDF_GITHUB_ASSETS ?= dl.espressif.com/github_assets
IDF_INSTALL_PATH ?= $(shell echo `pwd`/esp-idf)
IDF_INSTALL_TOOLS_PATH ?= $(shell echo `pwd`/esp-idf-tools)

MAKEFLAGS += --silent
SHELL := /usr/bin/env bash

# CMakeLists.txt picks IDF_TARGET and the sdkconfigs/ fragments from DEVICE
IDF_PARAMS := -B $(BUILD) -DDEVICE=$(DEVICE) -DSDKCONFIG=$(SDKCONFIG) -DC64_RELEASE=$(RELEASE)

# Badgelink finds the badge over libusb by itself. Set BADGELINKPORT to a tty
# or to host:port (a badgenet proxy) to reach it another way.
BADGELINKPORT ?=
BADGELINK_CONN := $(if $(BADGELINKPORT),$(if $(shell echo '$(BADGELINKPORT)' | grep -E '^[^/]+:[0-9]+$$'),--tcp,--port) $(BADGELINKPORT))

export IDF_TOOLS_PATH
export IDF_GITHUB_ASSETS

# General targets

.PHONY: all
all: build

# Badgelink: install on the badge through the launcher's USB mode, never over
# a serial port

.PHONY: badgelink
badgelink:
	rm -rf badgelink
	git clone https://github.com/badgeteam/esp32-component-badgelink.git badgelink
	cd badgelink/tools; ./install.sh

# An upload replaces the app of the same slug. AppFS deletes the old copy
# before it looks for room, so an upload that fails for lack of room has
# already removed it. `badgelink/tools/badgelink.sh appfs usage` shows the room.
.PHONY: install
install: build
	cd badgelink/tools; ./badgelink.sh $(BADGELINK_CONN) appfs upload $(APP_SLUG) "$(APP_TITLE)" $(APP_REVISION) ../../$(BUILD)/application.bin

.PHONY: run
run:
	cd badgelink/tools; ./badgelink.sh $(BADGELINK_CONN) start $(APP_SLUG)

# Preparation

.PHONY: prepare
prepare: sdk

.PHONY: sdk
sdk:
	if test -d "$(IDF_INSTALL_PATH)"; then echo -e "ESP-IDF target folder exists!\r\nPlease remove the folder or un-set the environment variable."; exit 1; fi
	if test -d "$(IDF_INSTALL_TOOLS_PATH)"; then echo -e "ESP-IDF tools target folder exists!\r\nPlease remove the folder or un-set the environment variable."; exit 1; fi
	git clone --recursive --branch "$(IDF_VERSION)" https://github.com/espressif/esp-idf.git "$(IDF_INSTALL_PATH)" --depth=1 --shallow-submodules
	cd "$(IDF_INSTALL_PATH)"; git submodule update --init --recursive
	cd "$(IDF_INSTALL_PATH)"; bash install.sh all

.PHONY: eim-sdk
eim-sdk:
	eim install --do-not-track true -i $(IDF_VERSION)

.PHONY: check-sdk
check-sdk:
	if test -d "$(IDF_PATH)"; then \
		printf '%s\n' "ESP-IDF $(IDF_VERSION) found!"; \
	else \
		printf 'ESP-IDF SDK not found. %s\n' "Install ESP-IDF $(IDF_VERSION) with 'make prepare' (into this folder) or 'make eim-sdk' (with the Espressif installation manager), or set IDF_PATH and IDF_TOOLS_PATH, or put those paths in the files .IDF_PATH and .IDF_TOOLS_PATH in this folder." >&2; \
		exit 1; \
	fi

.PHONY: print-sdk
print-sdk:
	echo "ESP-IDF path:               $(IDF_PATH)"
	echo "ESP-IDF tools:              $(IDF_TOOLS_PATH)"
	echo "ESP-IDF source command:     $(IDF_SOURCE)"
	echo "ESP-IDF installation path:  $(IDF_INSTALL_PATH)"
	echo "ESP-IDF installation tools: $(IDF_INSTALL_TOOLS_PATH)"

.PHONY: reinstallsdk
reinstallsdk:
	cd "$(IDF_PATH)"; bash install.sh all

.PHONY: removesdk
removesdk:
	rm -rf "$(IDF_PATH)"
	rm -rf "$(IDF_TOOLS_PATH)"

.PHONY: refreshsdk
refreshsdk: removesdk sdk

.PHONY: menuconfig
menuconfig: check-sdk checkbuildenv
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) menuconfig

# Cleaning

.PHONY: clean
clean:
	rm -rf "$(BUILD)"
	rm -f "$(SDKCONFIG)"

.PHONY: fullclean
fullclean: clean
	rm -rf build
	rm -f sdkconfig_*
	rm -f sdkconfig
	rm -f sdkconfig.old
	rm -f sdkconfig.ci
	rm -f sdkconfig.defaults

.PHONY: distclean
distclean: fullclean
	rm -rf "$(IDF_INSTALL_PATH)"
	rm -rf "$(IDF_INSTALL_TOOLS_PATH)"
	rm -rf managed_components
	rm -rf dependencies.lock
	rm -rf .cache

# Check if build environment is set up correctly
.PHONY: checkbuildenv
checkbuildenv:
	if [ -z "$(IDF_PATH)" ]; then echo "IDF_PATH is not set!"; exit 1; fi
	if [ -z "$(IDF_TOOLS_PATH)" ]; then echo "IDF_TOOLS_PATH is not set!"; exit 1; fi

# Building

.PHONY: build
build: check-sdk checkbuildenv
	source "$(IDF_SOURCE)" >/dev/null && idf.py $(IDF_PARAMS) build

.PHONY: reconfigure
reconfigure: check-sdk checkbuildenv
	source "$(IDF_SOURCE)" >/dev/null && idf.py $(IDF_PARAMS) reconfigure

# Tests: the host suites, no ESP-IDF and no hardware needed

.PHONY: test
test:
	$(MAKE) -C main/src/images/test run
	$(MAKE) -C main/src/drive/test run
	$(MAKE) -C main/src/test run
	$(MAKE) -C components/hidhost/test_native test

# The whole emulator built for a normal machine (see CLAUDE.md)
.PHONY: host
host:
	$(MAKE) -C host -j8

# Tools

# Copies a 1541 DOS ROM out of a local VICE install. The ROM is copyrighted and
# is not in this repo. Pass the c64prg directory on a mounted card to put it
# straight there, otherwise it lands in ./1541.rom to be copied by hand:
#
#   make drive-rom
#   make drive-rom DEST=/run/media/$(USER)/SDCARD/c64prg
.PHONY: drive-rom
drive-rom:
	tools/get-drive-rom.sh $(DEST)

.PHONY: size
size:
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) size

.PHONY: size-components
size-components:
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) size-components

.PHONY: size-files
size-files:
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) size-files

# Formatting

.PHONY: format
format:
	find main/ -iname '*.h' -o -iname '*.c' -o -iname '*.cpp' | xargs clang-format -i

# Serial flashing, for boards without a launcher. On a Tanmatsu it writes over
# the bootloader and the launcher, and badgelink goes with them, so it is
# refused there: use `make install` instead.

.PHONY: no-serial-flash
no-serial-flash:
	if [ "$(DEVICE)" = "tanmatsu" ]; then echo "Refusing to flash a Tanmatsu over serial: it overwrites the launcher. Use 'make install'." >&2; exit 1; fi

.PHONY: flash
flash: no-serial-flash build
	source "$(IDF_SOURCE)" && \
	idf.py $(IDF_PARAMS) flash -p $(PORT)

.PHONY: flashmonitor
flashmonitor: no-serial-flash build
	source "$(IDF_SOURCE)" && \
	idf.py $(IDF_PARAMS) flash -p $(PORT) monitor

# On a Tanmatsu, /dev/ttyACM0 may be the radio's console, and opening that
# resets the radio and crashes the badge. Name the P4's console explicitly.
.PHONY: monitor
monitor:
	if [ "$(DEVICE)" = "tanmatsu" ] && [ "$(origin PORT)" = "file" ]; then echo "Set PORT to the P4's console. Tell it from the radio's first: opening the radio's crashes the badge." >&2; exit 1; fi
	source "$(IDF_SOURCE)" && idf.py $(IDF_PARAMS) monitor -p $(PORT)
