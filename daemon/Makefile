SDK_DIR ?= $(HOME)/sdk
QNX_CPU ?= armle-v7
QCC ?= qcc
CXX ?= g++

TARGET := build/nbt_term_daemon
SOURCE := src/nbt_term_daemon.cpp
SDK_SOURCES := \
	$(SDK_DIR)/src/accessory.cpp \
	$(SDK_DIR)/src/accessory_link.cpp \
	$(SDK_DIR)/src/accessory_reader.cpp \
	$(SDK_DIR)/src/readers/accessory_wire.cpp

INCLUDES := -I$(SDK_DIR)/include -I$(SDK_DIR)/src -I$(SDK_DIR)/src/readers
BASE_FLAGS := -std=c++11 -Wall -Wextra

ifeq ($(QNX_CPU),armle-v7)
CPU_FLAGS := -Vgcc_ntoarmv7le -Wc,-marm
else ifeq ($(QNX_CPU),x86)
CPU_FLAGS := -Vgcc_ntox86
else
$(error Unsupported QNX_CPU $(QNX_CPU); use armle-v7 or x86)
endif

.PHONY: qnx check-syntax clean

qnx: $(TARGET)

$(TARGET): $(SOURCE) $(SDK_SOURCES)
	@mkdir -p build
	$(QCC) $(CPU_FLAGS) $(BASE_FLAGS) $(INCLUDES) \
		$(SOURCE) $(SDK_SOURCES) -lsocket -lm -pthread -o $@

check-syntax:
	$(CXX) $(BASE_FLAGS) $(INCLUDES) -fsyntax-only $(SOURCE)

clean:
	rm -rf build
