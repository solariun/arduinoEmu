// arduinoEmu - small helpers the library's headers share.
// SPDX-License-Identifier: MIT
#ifndef ARDUINOEMU_UTIL_H
#define ARDUINOEMU_UTIL_H

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

namespace arduinoemu {

static const uint32_t ELF_MACHINE_ARM = 40;
static const uint32_t ELF_SHT_NOBITS = 8;
static const uint32_t AVR_DATA_BASE = 0x800000, AVR_DATA_SPAN = 0x10000;   // avr-gcc ELF files: SRAM byte n is 0x800000 + n

namespace detail {

inline std::string strf(const char *f, ...) __attribute__((format(printf, 1, 2)));
inline std::string strf(const char *f, ...) {
    char b[1024];   // most texts fit; a longer one is formatted again at its exact size (never cut short)
    va_list ap, again;
    va_start(ap, f);
    va_copy(again, ap);
    int n = vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    if (n < 0) { va_end(again); return std::string(); }
    if ((size_t)n < sizeof b) { va_end(again); return std::string(b, (size_t)n); }
    std::string out((size_t)n + 1, '\0');
    vsnprintf(&out[0], out.size(), f, again);
    va_end(again);
    out.resize((size_t)n);
    return out;
}

// a duration with its unit: "1.5s", "250ms", "8.68us"
inline std::string fmt_time(double s) {
    double a = std::fabs(s);
    if (a >= 0.9995) return strf("%.3gs", s); // (0.9995 ms rounds to "1ms", not "1e+03us")
    if (a >= 0.9995e-3) return strf("%.3gms", s * 1e3);
    return strf("%.3gus", s * 1e6);
}

// "8K", "2048" -> bytes (the --ram / --flash options)
inline long parse_size(const char *t) {
    char *e = 0;
    long v = strtol(t, &e, 10);
    if (e && (*e == 'k' || *e == 'K')) v *= 1024;
    return v;
}

// "20M", "20MHz", "8000k", "16000000" -> Hz (the --freq option)
inline double parse_freq(const char *t) {
    char *e = 0;
    double v = strtod(t, &e);
    if (e && (*e == 'm' || *e == 'M')) v *= 1e6;
    else if (e && (*e == 'k' || *e == 'K')) v *= 1e3;
    return v;
}

// seconds on a monotonic clock
inline double mono() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

} // namespace detail
} // namespace arduinoemu

#endif
