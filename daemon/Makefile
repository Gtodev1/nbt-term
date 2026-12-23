SDK_DIR ?= $(HOME)/sdk
QNX_CPU ?= armle-v7
QCC ?= qcc
CXX ?= g++

SOURCES := src/nbt_term_daemon.cpp \
	$(SDK_DIR)/src/accessory.cpp \
	$(SDK_DIR)/src/accessory_link.cpp \
	$(SDK_DIR)/src/accessory_reader.cpp \
	$(SDK_DIR)/src/readers/accessory_wire.cpp
INCLUDES := -I$(SDK_DIR)/include -I$(SDK_DIR)/src -I$(SDK_DIR)/src/readers
COMMON_FLAGS := -std=c++11 -Wall -Wextra -pthread $(INCLUDES)

ifeq ($(QNX_CPU),armle-v7)
QNX_ARCH_FLAGS := -Vgcc_ntoarmv7le -Wc,-marm
else ifeq ($(QNX_CPU),x86)
QNX_ARCH_FLAGS := -Vgcc_ntox86
else
$(error Unsupported QNX_CPU '$(QNX_CPU)' (use armle-v7 or x86))
endif

.PHONY: qnx check-syntax clean

qnx: build/nbt_term_daemon

build/nbt_term_daemon: $(SOURCES)
	mkdir -p build
	$(QCC) $(COMMON_FLAGS) $(QNX_ARCH_FLAGS) $(SOURCES) -o $@ -lsocket -lm

check-syntax:
	$(CXX) -std=c++11 -Wall -Wextra -fsyntax-only $(INCLUDES) src/nbt_term_daemon.cpp

clean:
	rm -rf build
