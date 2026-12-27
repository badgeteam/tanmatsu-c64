# Host side tests for the 6502 core. Two of them, and both have to pass:
#
#     make -C main/src/test run
#
# cpu_test runs Klaus Dormann's functional test suite, which checks what each
# instruction leaves behind and says nothing at all about how long it took.
# cycle_test checks the timing that suite is blind to, which is what fast
# loaders depend on. vic_test checks the pixels the VIC actually produces,
# which nothing else does: every other check on the VIC compares one build
# against another and can only say that something changed. mouse_test checks
# what a USB mouse looks like to the C64 as a 1351 or a KoalaPad. c64_test
# checks what lies between the CPU and the VIC: what a register read returns,
# and when a write raises the raster interrupt. sid_test checks what a program
# reads back from the SID, and the filter. tape_test checks the datasette:
# its edges on CIA 1's FLAG to the cycle, the motor and PLAY, and with a VICE
# install's ROMs a whole kernal LOAD from tape. menu_test checks how one moves
# through the menu's lists, and what is drawn for it.
# Run just one with `make klaus`, `make cycles`, `make vic`, `make mouse`,
# `make c64`, `make sid`, `make tape` or `make menu`.

CXX      ?= g++
CXXFLAGS ?= -std=gnu++26 -Wall -Wextra -O2 -g

KLAUS_SRCS  = cpu_test.cpp ../CPU6502.cpp
CYCLE_SRCS  = cycle_test.cpp ../CPU6502.cpp

# The VIC drags in the display and the SID, so it builds against the same shim
# the host build uses.
VIC_SRCS    = vic_test.cpp ../VIC.cpp ../sid/sid.cpp
VIC_FLAGS   = -std=gnu++26 -O2 -g -DHOST_BUILD -I.. -I../../../host/shim

MOUSE_SRCS  = mouse_test.cpp ../C64Mouse.cpp

SID_SRCS    = sid_test.cpp ../sid/SidReadback.cpp ../sid/sid.cpp

# CPUC64 takes the whole machine with it, the drive included: the host build's
# sources, without its main.
C64_SRCS    = c64_test.cpp ../CPUC64.cpp ../C64Mouse.cpp ../VIC.cpp ../CIA.cpp ../CPU6502.cpp \
              ../Joystick.cpp ../drive/Drive1541.cpp ../drive/DiskController.cpp ../drive/Gcr.cpp \
              ../drive/Via6522.cpp ../drive/D64Disk.cpp ../drive/CbmDos.cpp ../drive/IecBus.cpp \
              ../menuoverlay/MenuDataStore.cpp ../sid/sid.cpp ../sid/SidReadback.cpp \
              ../Datasette.cpp ../images/TapImage.cpp ../Cartridge.cpp ../images/CrtImage.cpp
C64_FLAGS   = $(VIC_FLAGS) -I../drive -pthread

TAPE_SRCS   = tape_test.cpp $(filter-out c64_test.cpp,$(C64_SRCS))

MENU_SRCS   = menu_test.cpp ../menuoverlay/MenuList.cpp ../menuoverlay/MenuBaseClass.cpp \
              ../menuoverlay/MenuDataStore.cpp

.PHONY: run klaus cycles vic mouse c64 sid tape menu clean
run: klaus cycles vic mouse c64 sid tape menu

klaus: cpu_test
	./cpu_test 6502_functional_test.bin

cycles: cycle_test
	./cycle_test

cpu_test: $(KLAUS_SRCS) ../CPU6502.hpp
	$(CXX) $(CXXFLAGS) -I.. -o $@ $(KLAUS_SRCS)

cycle_test: $(CYCLE_SRCS) ../CPU6502.hpp
	$(CXX) $(CXXFLAGS) -I.. -o $@ $(CYCLE_SRCS)

vic: vic_test
	./vic_test

vic_test: $(VIC_SRCS) ../VIC.hpp
	$(CXX) $(VIC_FLAGS) -o $@ $(VIC_SRCS)

mouse: mouse_test
	./mouse_test

mouse_test: $(MOUSE_SRCS) ../C64Mouse.hpp
	$(CXX) $(CXXFLAGS) -I.. -o $@ $(MOUSE_SRCS)

c64: c64_test
	./c64_test

c64_test: $(C64_SRCS) ../CPUC64.hpp ../VIC.hpp ../CPU6502.hpp ../Cartridge.hpp ../images/CrtImage.hpp
	$(CXX) $(C64_FLAGS) -o $@ $(C64_SRCS)

sid: sid_test
	./sid_test

sid_test: $(SID_SRCS) ../sid/SidReadback.hpp ../sid/sid.hpp
	$(CXX) $(VIC_FLAGS) -Wall -Wextra -o $@ $(SID_SRCS)

tape: tape_test
	./tape_test

tape_test: $(TAPE_SRCS) ../CPUC64.hpp ../CIA.hpp ../Datasette.hpp ../images/TapImage.hpp
	$(CXX) $(C64_FLAGS) -o $@ $(TAPE_SRCS)

menu: menu_test
	./menu_test

menu_test: $(MENU_SRCS) ../menuoverlay/MenuList.hpp ../menuoverlay/MenuBaseClass.hpp
	$(CXX) $(VIC_FLAGS) -o $@ $(MENU_SRCS)

clean:
	rm -f cpu_test cycle_test vic_test mouse_test c64_test sid_test tape_test menu_test
