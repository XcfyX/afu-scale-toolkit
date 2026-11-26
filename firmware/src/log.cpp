#include "log.h"

#include <stdarg.h>

static bool s_uart0 = false;

void logBegin(unsigned long baud) {
    // 显式指定 UART0 引脚：S3 上 RX=44 / TX=43，板上 CH340 就接这两个脚
    Serial0.begin(baud, SERIAL_8N1, 44, 43);
    Serial0.println();
    Serial0.println("[BOOT] uart0 ok");
    Serial0.flush();

    Serial.begin(baud);   // USB CDC（ARDUINO_USB_CDC_ON_BOOT=1）
    s_uart0 = true;
}

static void writeBoth(const char *buf, size_t n) {
    if (!n) return;
    Serial.write((const uint8_t *)buf, n);
    if (s_uart0) Serial0.write((const uint8_t *)buf, n);
}

void logPrintf(const char *fmt, ...) {
    char stackBuf[256];

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(stackBuf, sizeof(stackBuf), fmt, ap);
    va_end(ap);

    if (n < 0) return;
    if ((size_t)n < sizeof(stackBuf)) {
        writeBoth(stackBuf, (size_t)n);
        return;
    }

    char *heap = (char *)malloc((size_t)n + 1);
    if (!heap) {
        writeBoth(stackBuf, sizeof(stackBuf) - 1);
        return;
    }
    va_start(ap, fmt);
    vsnprintf(heap, (size_t)n + 1, fmt, ap);
    va_end(ap);
    writeBoth(heap, (size_t)n);
    free(heap);
}

void logPrintln() { logPrintf("\n"); }
void logPrintln(const char *s) { logPrintf("%s\n", s ? s : ""); }
void logPrintln(const String &s) { logPrintf("%s\n", s.c_str()); }
