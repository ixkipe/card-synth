// Host-test shim for sd_files' <Arduino.h> (PC unit tests only).
#pragma once
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>

enum { FILE_READ = 0, FILE_WRITE = 1 };

class SerialClass {
public:
  void printf(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
  }
  void print(const char *s) { fprintf(stderr, "%s", s); }
  void println(const char *s = "") { fprintf(stderr, "%s\n", s); }
};
extern SerialClass Serial;
