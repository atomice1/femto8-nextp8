/**
 * Copyright (C) 2026 Chris January
 *
 * Network TLS interface using mbedTLS (nextp8 platform)
 *
 * This implements the TLS encryption layer using mbedTLS.
 * It wraps the TCP transport layer (ESP8266 via AT commands).
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "p8_emu.h"
#include "p8_net_tcp.h"
#include "p8_net_tls.h"
#include "strtcpy.h"
#include "p8_net_trace.h"

#if defined(NEXTP8) || defined(USE_MBEDTLS)

/* mbedTLS includes */
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/error.h"
#include "mbedtls/debug.h"

/* PSA crypto for PRNG initialization */
#include "psa/crypto.h"

/* AT command timeout (in microseconds) */
#define TLS_TIMEOUT_US 5000000  /* 5 seconds */

#define HOSTNAME_MAX_LEN 256

/* Connection state */
static bool tls_active = false;      /* ssl_ctx set up and TCP connected */
static bool tls_connected = false;   /* handshake done, not yet EOF/error */
static bool tls_initialized = false; /* PSA crypto and ssl_conf set up */

/* mbedTLS context structures */
static mbedtls_ssl_context ssl_ctx;
static mbedtls_ssl_config ssl_conf;
static char hostname_buf[HOSTNAME_MAX_LEN];

/* mbedTLS error to string conversion (for debugging) */
static void print_ssl_error(const char *msg, int ret)
{
    char error_buf[256];
    mbedtls_strerror(ret, error_buf, sizeof(error_buf));
    NET_TRACE("%s: -0x%04x %s", msg, (unsigned)-ret, error_buf);
}

/* mbedTLS send callback - wraps TCP send */
static int mbedtls_send_callback(void *ctx, const unsigned char *buf, size_t len)
{
    int ret = net_tcp_send(buf, len);
    NET_TRACE("send(%lu) -> %d", (unsigned long)len, ret);
    if (ret < 0) {
        if (ret == -EAGAIN || ret == -EWOULDBLOCK) {
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return (int)len;
}

/* mbedTLS recv callback - wraps TCP recv */
static int mbedtls_recv_callback(void *ctx, unsigned char *buf, size_t len)
{
    int ret = net_tcp_recv(buf, len);
    NET_TRACE("recv(%lu) -> %d", (unsigned long)len, ret);
    if (ret < 0) {
        if (ret == -EAGAIN || ret == -EWOULDBLOCK) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    if (ret == 0) {
        return MBEDTLS_ERR_SSL_CONN_EOF;
    }
    return ret;
}

static void my_debug(void *ctx, int level,
                     const char *file, int line,
                     const char *str)
{
    ((void) level);

    fprintf((FILE *) ctx, "%s:%04d: %s", file, line, str);
    fflush((FILE *) ctx);
}

int net_tls_init(void)
{
    int ret;

    if (tls_initialized) {
        return 0;
    }

    /* Initialize PSA crypto (required for PRNG in mbedTLS 4.x) */
    NET_TRACE("psa_crypto_init");
    psa_status_t status = psa_crypto_init();
    NET_TRACE("psa_crypto_init -> %ld", (long)status);
    if (status != PSA_SUCCESS) {
        return -1;
    }

    /* Initialize mbedTLS configuration (shared by all connections) */
    mbedtls_ssl_config_init(&ssl_conf);

    mbedtls_ssl_conf_dbg(&ssl_conf, my_debug, stdout);

    /* Set up SSL configuration */
    if ((ret = mbedtls_ssl_config_defaults(&ssl_conf,
                                           MBEDTLS_SSL_IS_CLIENT,
                                           MBEDTLS_SSL_TRANSPORT_STREAM,
                                           MBEDTLS_SSL_PRESET_DEFAULT)) != 0) {
        print_ssl_error("mbedtls_ssl_config_defaults failed", ret);
        mbedtls_ssl_config_free(&ssl_conf);
        return -1;
    }

    /* Set authentication mode (disable verification for flexibility) */
    mbedtls_ssl_conf_authmode(&ssl_conf, MBEDTLS_SSL_VERIFY_NONE);

    tls_initialized = true;
    return 0;
}

int net_tls_connect(const char *remote_ip, unsigned remote_port, const char *hostname)
{
    int ret;

    if (tls_active) {
        errno = EISCONN;
        return -1;
    }

    if (!tls_initialized) {
        if (net_tls_init() < 0) {
            return -1;
        }
    }

    /* Set up a fresh SSL context for this connection */
    mbedtls_ssl_init(&ssl_ctx);
    if ((ret = mbedtls_ssl_setup(&ssl_ctx, &ssl_conf)) != 0) {
        print_ssl_error("mbedtls_ssl_setup failed", ret);
        mbedtls_ssl_free(&ssl_ctx);
        errno = ENOMEM;
        return -1;
    }

    /* First establish TCP connection */
    NET_TRACE("net_tcp_connect(%s, %u)", remote_ip, remote_port);
    if (net_tcp_connect(remote_ip, remote_port) < 0) {
        NET_TRACE("net_tcp_connect failed, errno %d", errno);
        mbedtls_ssl_free(&ssl_ctx);
        return -1;
    }

    /* Set hostname for SNI */
    if (hostname && strlen(hostname) < HOSTNAME_MAX_LEN) {
        strtcpy(hostname_buf, hostname, HOSTNAME_MAX_LEN - 1);
        hostname_buf[HOSTNAME_MAX_LEN - 1] = '\0';
        mbedtls_ssl_set_hostname(&ssl_ctx, hostname_buf);
    } else {
        mbedtls_ssl_set_hostname(&ssl_ctx, remote_ip);
    }

    /* Set mbedTLS BIO callbacks to use TCP transport */
    mbedtls_ssl_set_bio(&ssl_ctx, NULL, mbedtls_send_callback, mbedtls_recv_callback, NULL);

    /* Perform SSL handshake */
    NET_TRACE("handshake");
    while ((ret = mbedtls_ssl_handshake(&ssl_ctx)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            print_ssl_error("mbedtls_ssl_handshake failed", ret);
            mbedtls_ssl_free(&ssl_ctx);
            net_tcp_close();
            errno = ECONNREFUSED;
            return -1;
        }
    }

    NET_TRACE("handshake OK");
    tls_active = true;
    tls_connected = true;
    return 0;
}

int net_tls_send(const void *data, unsigned length)
{
    int ret;

    if (!tls_connected) {
        errno = ENOTCONN;
        return -1;
    }

    /* mbedtls_ssl_write may write less than requested (at most one
       record per call), so loop until everything has been sent. */
    const unsigned char *ptr = (const unsigned char *)data;
    while (length > 0) {
        ret = mbedtls_ssl_write(&ssl_ctx, ptr, length);
        if (ret > 0) {
            ptr += ret;
            length -= (unsigned)ret;
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ ||
                   ret == MBEDTLS_ERR_SSL_WANT_WRITE ||
                   ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            continue;  /* Would block: call again with the same data */
        } else {
            print_ssl_error("mbedtls_ssl_write failed", ret);
            errno = EIO;
            return -1;
        }
    }
    return 0;
}

ssize_t net_tls_recv(void *data, unsigned max_length)
{
    int ret;

    if (!tls_connected) {
        errno = ENOTCONN;
        return -1;
    }


    for (;;) {
        ret = mbedtls_ssl_read(&ssl_ctx, data, max_length);

        if (ret > 0) {
            return ret;
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ ||
                   ret == MBEDTLS_ERR_SSL_WANT_WRITE ||
                   ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            /* No application data yet (e.g. a TLS 1.3 session ticket
               arrived after the handshake): returning 0 would look like
               EOF to the caller, so read again. */
            continue;
        } else if (ret == 0 ||
                   ret == MBEDTLS_ERR_SSL_CONN_EOF ||
                   ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            /* Transport EOF (mbedtls_ssl_read returns 0) or close_notify */
            tls_connected = false;
            return 0;
        } else {
            print_ssl_error("mbedtls_ssl_read failed", ret);
            tls_connected = false;
            errno = EIO;
            return -1;
        }
    }
}

int net_tls_close(void)
{
    /* Clean up even if a read has already hit EOF or an error
       (tls_connected false): the context and TCP link are still open. */
    if (!tls_active) {
        errno = ENOTCONN;
        return -1;
    }

    /* Send SSL closure alert */
    if (tls_connected)
        mbedtls_ssl_close_notify(&ssl_ctx);

    /* Free this connection's SSL context.  PSA crypto and ssl_conf stay
       initialized for the next connection. */
    mbedtls_ssl_free(&ssl_ctx);

    /* Close TCP connection (may already be closed by the remote end) */
    net_tcp_close();

    tls_active = false;
    tls_connected = false;
    return 0;
}

#endif /* NEXTP8 */
