/**
 * Copyright (C) 2026 Chris January
 *
 * Optional tracing for the BBS download path (cache -> BBS -> HTTP ->
 * net -> TLS).  Uncomment NET_TRACE_ENABLED to print "[net <ms>] ..." lines
 * to stderr.
 */

#ifndef P8_NET_TRACE_H
#define P8_NET_TRACE_H

// #define NET_TRACE_ENABLED

#ifdef NET_TRACE_ENABLED
#include <errno.h>
#include <stdio.h>
#ifdef NEXTP8
#include <stdint.h>
#include "mmio.h"
#include "nextp8.h"
#else
#include <time.h>
#endif

static __attribute__((unused)) unsigned long net_trace_ms(void)
{
#ifdef NEXTP8
    return (unsigned long)(MMIO_REG64(_UTIMER_1MHZ) / 1000);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000);
#endif
}

/* Starts with a newline so it does not run into the BSP's ESP traffic
   echo.  The number is milliseconds since boot. */
#define NET_TRACE(fmt, ...) \
    do { \
        int net_trace_saved_errno_ = errno; \
        fprintf(stderr, "\n[net %lu] %s: " fmt "\n", net_trace_ms(), __func__, ##__VA_ARGS__); \
        fflush(stderr); \
        errno = net_trace_saved_errno_; \
    } while (0)
#else
#define NET_TRACE(fmt, ...) ((void)0)
#endif

#endif /* P8_NET_TRACE_H */
