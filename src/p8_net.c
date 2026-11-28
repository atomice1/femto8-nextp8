/**
 * Copyright (C) 2026 Chris January
 *
 * Network interface - thin dispatch layer for mbedTLS/OpenSSL mode
 *
 * This file provides the public API (net_connect_tcp, net_connect_ssl, etc.)
 * that dispatches to the appropriate TCP or TLS implementation.
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "p8_emu.h"
#include "p8_net.h"
#include "p8_net_tcp.h"
#include "p8_net_tls.h"
#include "p8_net_trace.h"

/* Connection state */
static bool connection_active = false;
static bool is_ssl_connection = false;

int net_connect_tcp(const char *remote_ip, unsigned remote_port)
{
    if (connection_active) {
        errno = EISCONN;
        return -1;
    }

    int ret = net_tcp_connect(remote_ip, remote_port);
    if (ret == 0) {
        connection_active = true;
        is_ssl_connection = false;
    }
    return ret;
}

int net_connect_ssl(const char *remote_ip, unsigned remote_port, const char *hostname)
{
    if (connection_active) {
        errno = EISCONN;
        return -1;
    }

    /* Initialize TLS layer if not already done */
    NET_TRACE("net_tls_init");
    if (net_tls_init() < 0) {
        NET_TRACE("net_tls_init failed, errno %d", errno);
        return -1;
    }
    NET_TRACE("net_tls_init OK");

    /* Connect with TLS */
    if (net_tls_connect(remote_ip, remote_port, hostname) < 0) {
        NET_TRACE("net_tls_connect failed, errno %d", errno);
        return -1;
    }
    NET_TRACE("net_tls_connect OK");

    connection_active = true;
    is_ssl_connection = true;
    return 0;
}

int net_send(const void *data, unsigned length)
{
    if (!connection_active) {
        errno = ENOTCONN;
        return -1;
    }

    if (is_ssl_connection) {
        return net_tls_send(data, length);
    } else {
        return net_tcp_send(data, length);
    }
}

ssize_t net_recv(void *data, unsigned max_length)
{
    if (!connection_active) {
        errno = ENOTCONN;
        return -1;
    }

    if (is_ssl_connection) {
        return net_tls_recv(data, max_length);
    } else {
        return net_tcp_recv(data, max_length);
    }
}

int net_close(void)
{
    if (!connection_active) {
        errno = ENOTCONN;
        return -1;
    }

    int ret;
    if (is_ssl_connection) {
        /* Close TLS layer first */
        net_tls_close();
        ret = 0;
    } else {
        ret = net_tcp_close();
    }

    connection_active = false;
    is_ssl_connection = false;
    return ret;
}
