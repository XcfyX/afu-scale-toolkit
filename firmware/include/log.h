#pragma once

#include <Arduino.h>

// 双路日志：原生 USB CDC（Serial）+ UART0（Serial0 / CH340 那个口）
// 这样只插 CH340 也能一边烧录一边看日志。
void logBegin(unsigned long baud = 115200);
void logPrintf(const char *fmt, ...);
void logPrintln();
void logPrintln(const char *s);
void logPrintln(const String &s);
