# SPDX-FileCopyrightText: 2020-2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0
#
# Traditional GNU Makefile — no CMake required.
# Targets: all (default), tools, install, install-tools, uninstall, clean
#
# Usage examples:
#   make                               # build libflasher.a
#   make tools                         # build libflasher.a + esp_flasher binary
#   make PORT=LINUX LINUX_PORT_GPIO=1  # with libgpiod GPIO control
#   make PORT=USER_DEFINED             # no port compiled; link your own
#   make install PREFIX=/usr/local
#   make install-tools PREFIX=/usr/local
#   make BUILDDIR=out                  # change output directory

# ---------------------------------------------------------------------------
# Toolchain
# ---------------------------------------------------------------------------
CC  ?= gcc
AR  ?= ar
INSTALL ?= install

# ---------------------------------------------------------------------------
# Directories
# ---------------------------------------------------------------------------
BUILDDIR ?= build_make
PREFIX   ?= /usr/local

# ---------------------------------------------------------------------------
# Port selection  (LINUX | USER_DEFINED)
# On non-CMake builds only the LINUX and USER_DEFINED ports are supported.
# STM32 and PI_PICO require their own SDK and must be built with CMake.
# ---------------------------------------------------------------------------
PORT ?= LINUX

# Set to 1 to enable GPIO control via libgpiod (only for PORT=LINUX)
LINUX_PORT_GPIO ?= 0

# ---------------------------------------------------------------------------
# Flasher options (same defaults as CMakeLists.txt)
# ---------------------------------------------------------------------------
SERIAL_FLASHER_DEBUG_TRACE       ?= false
SERIAL_FLASHER_RESET_HOLD_TIME_MS ?= 100
SERIAL_FLASHER_BOOT_HOLD_TIME_MS  ?= 50
SERIAL_FLASHER_WRITE_BLOCK_RETRIES ?= 3
SERIAL_FLASHER_RESET_INVERT      ?= false
SERIAL_FLASHER_BOOT_INVERT       ?= false

# ---------------------------------------------------------------------------
# Core sources (protocol-agnostic, always compiled)
# ---------------------------------------------------------------------------
SRCS := \
    src/md5_hash.c \
    src/esp_loader.c \
    src/esp_targets.c \
    src/esp_sdio_stubs.c \
    src/stubs/esp_stubs_table.c \
    src/stubs/esp_stub_esp8266.c \
    src/stubs/esp_stub_esp32.c \
    src/stubs/esp_stub_esp32s2.c \
    src/stubs/esp_stub_esp32c3.c \
    src/stubs/esp_stub_esp32s3.c \
    src/stubs/esp_stub_esp32c2.c \
    src/stubs/esp_stub_esp32c5.c \
    src/stubs/esp_stub_esp32h2.c \
    src/stubs/esp_stub_esp32c6.c \
    src/stubs/esp_stub_esp32p4.c \
    src/stubs/esp_stub_esp32p4rev1.c \
    src/stubs/esp_stub_esp32c61.c \
    src/protocol_serial.c \
    src/protocol_uart.c \
    src/protocol_spi.c \
    src/protocol_sdio.c \
    src/slip.c

# ---------------------------------------------------------------------------
# Port sources
# ---------------------------------------------------------------------------
ifeq ($(PORT),LINUX)
    SRCS += port/linux_port.c
    ifeq ($(LINUX_PORT_GPIO),1)
        EXTRA_CFLAGS  += -DLINUX_PORT_GPIO
        EXTRA_LDFLAGS += -lgpiod
    endif
else ifeq ($(PORT),USER_DEFINED)
    # nothing — caller links their own port object
else
    $(error Unsupported PORT=$(PORT). Use LINUX or USER_DEFINED)
endif

# ---------------------------------------------------------------------------
# Compiler flags
# ---------------------------------------------------------------------------
CFLAGS += -Wall -Wstrict-prototypes
CFLAGS += -I include -I port -I private_include
CFLAGS += -DSERIAL_FLASHER_DEBUG_TRACE=$(SERIAL_FLASHER_DEBUG_TRACE)
CFLAGS += -DSERIAL_FLASHER_RESET_HOLD_TIME_MS=$(SERIAL_FLASHER_RESET_HOLD_TIME_MS)
CFLAGS += -DSERIAL_FLASHER_BOOT_HOLD_TIME_MS=$(SERIAL_FLASHER_BOOT_HOLD_TIME_MS)
CFLAGS += -DSERIAL_FLASHER_WRITE_BLOCK_RETRIES=$(SERIAL_FLASHER_WRITE_BLOCK_RETRIES)
CFLAGS += -DSERIAL_FLASHER_RESET_INVERT=$(SERIAL_FLASHER_RESET_INVERT)
CFLAGS += -DSERIAL_FLASHER_BOOT_INVERT=$(SERIAL_FLASHER_BOOT_INVERT)
CFLAGS += $(EXTRA_CFLAGS)

LDFLAGS += $(EXTRA_LDFLAGS)

# ---------------------------------------------------------------------------
# Objects
# ---------------------------------------------------------------------------
OBJS := $(addprefix $(BUILDDIR)/,$(SRCS:.c=.o))

LIB  := $(BUILDDIR)/libflasher.a

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------
TOOL_SRC := tools/esp32-prog.c
TOOL_BIN := $(BUILDDIR)/esp32-prog

.PHONY: all tools install install-tools uninstall clean

all: $(LIB)

tools: $(LIB) $(TOOL_BIN)

$(LIB): $(OBJS)
	$(AR) rcs $@ $^
	@echo "Built $@"

$(TOOL_BIN): $(TOOL_SRC) $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< -o $@ -L$(BUILDDIR) -lflasher $(LDFLAGS)
	@echo "Built $@"

$(BUILDDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
INSTALL_LIBDIR     := $(DESTDIR)$(PREFIX)/lib
INSTALL_INCLUDEDIR := $(DESTDIR)$(PREFIX)/include
INSTALL_PKGDIR     := $(DESTDIR)$(PREFIX)/lib/pkgconfig

install: $(LIB)
	$(INSTALL) -d $(INSTALL_LIBDIR) $(INSTALL_INCLUDEDIR) $(INSTALL_PKGDIR)
	$(INSTALL) -m 644 $(LIB) $(INSTALL_LIBDIR)/
	$(INSTALL) -m 644 include/esp_loader.h \
	                   include/esp_loader_error.h \
	                   include/esp_loader_io.h \
	                   include/md5_ctx.h \
	                   include/serial_io.h \
	                   $(INSTALL_INCLUDEDIR)/
	$(INSTALL) -m 644 port/linux_port.h $(INSTALL_INCLUDEDIR)/
	@printf '[Description]\nName: esp-serial-flasher\nDescription: ESP serial flasher library\nVersion: 2.0.0\nLibs: -L$(PREFIX)/lib -lflasher %s\nCflags: -I$(PREFIX)/include\n' \
	    "$(LDFLAGS)" > $(INSTALL_PKGDIR)/esp-serial-flasher.pc
	$(INSTALL) -m 644 $(INSTALL_PKGDIR)/esp-serial-flasher.pc $(INSTALL_PKGDIR)/

install-tools: $(TOOL_BIN)
	$(INSTALL) -d $(DESTDIR)$(PREFIX)/bin
	$(INSTALL) -m 755 $(TOOL_BIN) $(DESTDIR)$(PREFIX)/bin/

uninstall:
	rm -f $(INSTALL_LIBDIR)/libflasher.a
	rm -f $(INSTALL_INCLUDEDIR)/esp_loader.h \
	      $(INSTALL_INCLUDEDIR)/esp_loader_error.h \
	      $(INSTALL_INCLUDEDIR)/esp_loader_io.h \
	      $(INSTALL_INCLUDEDIR)/md5_ctx.h \
	      $(INSTALL_INCLUDEDIR)/serial_io.h \
	      $(INSTALL_INCLUDEDIR)/linux_port.h
	rm -f $(INSTALL_PKGDIR)/esp-serial-flasher.pc

clean:
	rm -rf $(BUILDDIR)
