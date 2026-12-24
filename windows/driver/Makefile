MINGW_CC ?= x86_64-w64-mingw32-gcc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS := -lwinhttp -ladvapi32 -lspoolss
TARGET := labelstation_portmon.dll
SOURCES := labelstation_portmon.c
DEFS := labelstation_portmon.def

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(DEFS)
	$(MINGW_CC) $(CFLAGS) -shared -o $@ $(SOURCES) $(DEFS) $(LDLIBS)

clean:
	rm -f $(TARGET)
