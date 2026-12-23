# Angels95 Patcher - slim launcher/updater for Angels95.
#
# Windows: builds a GUI-subsystem executable (also supports --cli/--check/--update).
# Linux:   builds a console executable (uses curl for HTTPS and tar for .tar.gz).
#
#   make            build Angels95Patcher
#   make test       build + run unit tests and the local-HTTP integration test
#   make clean

# Default goal must be set BEFORE the -include below: an included .d file starts
# with a target line, and without this make would adopt that target as default.
.DEFAULT_GOAL := all

CXX ?= g++
WINDRES ?= windres
CC ?= gcc

OS_WIN := $(if $(filter Windows_NT,$(OS)),1,)
BUILD_DIR := build

ifeq ($(MODE),debug)
OPTFLAGS := -O0 -g
else
OPTFLAGS := -O2
endif

CXXFLAGS := $(OPTFLAGS) -std=c++20 -Wall -Wextra -Wno-unused-function -Isrc -Ithird_party/miniz
CFLAGS := $(OPTFLAGS) -std=c99 -Wno-unused-function -Ithird_party/miniz

ifeq ($(OS_WIN),1)
EXE := .exe
TARGET := Angels95Patcher$(EXE)
TEST_BIN := patcher_tests$(EXE)
PLATFORM_CXXFLAGS :=
PLATFORM_LDFLAGS := -static -static-libgcc -static-libstdc++
TARGET_LDFLAGS := -mwindows
PLATFORM_LIBS := -lwinhttp -lcomctl32 -lshell32 -ladvapi32 -luser32 -lgdi32 -lgdiplus -lole32
RES_OBJ := $(BUILD_DIR)/patcher_res.o
GUI_OBJ := $(BUILD_DIR)/main.o $(BUILD_DIR)/ui_win32.o
PYTHON ?= python
else
EXE :=
TARGET := Angels95Patcher
TEST_BIN := patcher_tests
PLATFORM_CXXFLAGS := -pthread
PLATFORM_LDFLAGS :=
TARGET_LDFLAGS :=
PLATFORM_LIBS := -lpthread
RES_OBJ :=
GUI_OBJ := $(BUILD_DIR)/main.o
PYTHON ?= python3
endif

CORE_OBJS := \
	$(BUILD_DIR)/core.o \
	$(BUILD_DIR)/http.o \
	$(BUILD_DIR)/json.o \
	$(BUILD_DIR)/sha256.o \
	$(BUILD_DIR)/zip.o \
	$(BUILD_DIR)/platform.o
MINIZ_OBJ := $(BUILD_DIR)/miniz.o
TEST_OBJ := $(BUILD_DIR)/unit_tests.o

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(GUI_OBJ) $(CORE_OBJS) $(MINIZ_OBJ) $(RES_OBJ)
	$(CXX) $(CXXFLAGS) $(PLATFORM_CXXFLAGS) $(TARGET_LDFLAGS) -o $@ $^ $(PLATFORM_LDFLAGS) $(PLATFORM_LIBS)

$(TEST_BIN): $(TEST_OBJ) $(CORE_OBJS) $(MINIZ_OBJ)
	$(CXX) $(CXXFLAGS) $(PLATFORM_CXXFLAGS) -o $@ $^ $(PLATFORM_LDFLAGS) $(PLATFORM_LIBS)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(PLATFORM_CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/unit_tests.o: tests/unit_tests.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(PLATFORM_CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/miniz.o: third_party/miniz/miniz.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

ifneq ($(OS_WIN),1)
$(BUILD_DIR)/miniz.o: CFLAGS += -pthread
endif

ifeq ($(OS_WIN),1)
$(BUILD_DIR)/patcher_res.o: src/patcher.rc src/patcher.manifest assets/angels95.ico assets/patcher_bg.jpg $(wildcard assets/slide_*.jpg) | $(BUILD_DIR)
	$(WINDRES) src/patcher.rc -O coff -o $@
endif

test: $(TEST_BIN) $(TARGET)
	./$(TEST_BIN)
	$(PYTHON) tests/integration_test.py --patcher "./$(TARGET)"

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(TEST_BIN)

-include $(wildcard $(BUILD_DIR)/*.d)
