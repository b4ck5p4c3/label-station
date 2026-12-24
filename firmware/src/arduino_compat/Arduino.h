// Minimal Arduino compatibility shim for PNGdec.
// PNGdec includes <Arduino.h> unless __LINUX__, __MACH__, or __MCUXPRESSO is
// defined. ESP-IDF has no Arduino core, so this header provides the few macros
// and standard headers PNGdec expects, mapping Arduino helpers to libc.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROGMEM
#define memcpy_P memcpy
