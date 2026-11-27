/**
 * Copyright (C) 2026 Chris January
 *
 * Network TLS interface using OpenSSL (Linux/Mac/Windows)
 *
 * This implements the TLS encryption layer using OpenSSL.
 * It wraps the TCP transport layer (POSIX sockets).
 */

#include <stdbool.h>
#include <string.h>
#include "p8_emu.h"
#include "p8_net_tcp.h"
#include "p8_net_tls.h"

#if defined(ENABLE_BBS_DOWNLOAD) && !defined(NEXTP8) && !defined(USE_MBEDTLS)

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
#define close(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <openssl/err.h>
#include <openssl/ssl.h>

/* Connection state */
static int sockfd = -1;
static SSL_CTX *ssl_ctx = NULL;
static SSL *ssl = NULL;
static bool is_ssl_connection = false;

/* Initialize SSL library (called once) */
static void net_ssl_init(void)
{
    static bool initialized = false;
    if (!initialized) {
#ifdef _WIN32
        WSADATA wsa_data;
        WSAStartup(MAKEWORD(2, 2), &wsa_data);
#endif
        SSL_library_init();
        SSL_load_error_strings();
        OpenSSL_add_all_algorithms();
        initialized = true;
    }
}

int net_tls_init(void)
{
    net_ssl_init();
    return 0;
}

int net_tls_connect(const char *remote_ip, unsigned remote_port, const char *hostname)
{
    /* Create TCP connection first */
    if (net_tcp_connect(remote_ip, remote_port) < 0) {
        return -1;
    }

    /* Get the TCP socket file descriptor */
    sockfd = net_tcp_get_fd();
    if (sockfd < 0) {
        net_tcp_close();
        errno = ENOTCONN;
        return -1;
    }

    /* Create SSL context */
    ssl_ctx = SSL_CTX_new(TLS_client_method());
    if (!ssl_ctx) {
        net_tcp_close();
        sockfd = -1;
        errno = ENOMEM;
        return -1;
    }

    /* Disable certificate verification for now (insecure but avoids need for CA) */
    SSL_CTX_set_verify(ssl_ctx, SSL_VERIFY_NONE, NULL);

    /* Create SSL object */
    ssl = SSL_new(ssl_ctx);
    if (!ssl) {
        SSL_CTX_free(ssl_ctx);
        ssl_ctx = NULL;
        net_tcp_close();
        sockfd = -1;
        errno = ENOMEM;
        return -1;
    }

    /* Attach socket to SSL */
    if (SSL_set_fd(ssl, sockfd) != 1) {
        SSL_free(ssl);
        ssl = NULL;
        SSL_CTX_free(ssl_ctx);
        ssl_ctx = NULL;
        net_tcp_close();
        sockfd = -1;
        errno = EIO;
        return -1;
    }

    /* Set hostname for SNI (Server Name Indication) */
    if (hostname && SSL_set_tlsext_host_name(ssl, hostname) != 1) {
        fprintf(stderr, "net_tls_connect: failed to set SNI hostname '%s'\n", hostname);
        /* Continue anyway, SNI is optional in theory */
    }

    /* Perform SSL handshake */
    if (SSL_connect(ssl) != 1) {
        SSL_free(ssl);
        ssl = NULL;
        SSL_CTX_free(ssl_ctx);
        ssl_ctx = NULL;
        net_tcp_close();
        sockfd = -1;
        errno = ECONNREFUSED;
        return -1;
    }

    is_ssl_connection = true;
    return 0;
}

int net_tls_send(const void *data, unsigned length)
{
    if (!ssl) {
        errno = ENOTCONN;
        return -1;
    }

    ssize_t sent = 0;
    const unsigned char *ptr = (const unsigned char *)data;

    while (sent < length) {
        ssize_t n;

        n = SSL_write(ssl, (const void *) ptr + sent, length - sent);
        if (n <= 0) {
            errno = EIO;
            return -1;
        }

        sent += n;
    }

    return 0;
}

ssize_t net_tls_recv(void *data, unsigned max_length)
{
    if (!ssl) {
        errno = ENOTCONN;
        return -1;
    }

    ssize_t n;

    n = SSL_read(ssl, data, max_length);
    if (n < 0) {
        errno = EIO;
        return -1;
    }

    return n;
}

int net_tls_close(void)
{
    if (!ssl) {
        errno = ENOTCONN;
        return -1;
    }

    if (ssl) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        ssl = NULL;
    }

    if (ssl_ctx) {
        SSL_CTX_free(ssl_ctx);
        ssl_ctx = NULL;
    }

    /* Close the TCP connection */
    net_tcp_close();

    return 0;
}

#endif
