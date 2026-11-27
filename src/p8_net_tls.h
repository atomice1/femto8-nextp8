/**
 * Copyright (C) 2026 Chris January
 *
 * Network TLS interface using mbedTLS (nextp8 platform)
 *
 * This implements the TLS encryption layer using mbedTLS.
 * It wraps the TCP transport layer (ESP8266 via AT commands).
 */

#ifndef P8_NET_TLS_H
#define P8_NET_TLS_H

#include <stddef.h>
#ifndef _WIN32
#include <sys/types.h>
#endif

/**
 * Initialize TLS context (called once at startup).
 *
 * @return 0 on success, -1 on failure
 */
int net_tls_init(void);

/**
 * Connect TLS session to remote host.
 *
 * @param remote_ip Remote IP address
 * @param remote_port Remote port number
 * @param hostname Hostname for SNI (Server Name Indication)
 * @return 0 on success, -1 on failure (check errno)
 */
int net_tls_connect(const char *remote_ip, unsigned remote_port, const char *hostname);

/**
 * Send data over TLS connection.
 *
 * @param data Data to send
 * @param length Number of bytes to send
 * @return >0 number of bytes sent, -1 on failure (check errno)
 */
int net_tls_send(const void *data, unsigned length);

/**
 * Receive data from TLS connection.
 *
 * @param data Output buffer for received data
 * @param max_length Maximum bytes to receive
 * @return >0 number of bytes received, 0 on EOF, -1 on failure (check errno)
 */
ssize_t net_tls_recv(void *data, unsigned max_length);

/**
 * Close TLS connection and free resources.
 *
 * @return 0 on success, -1 on failure (check errno)
 */
int net_tls_close(void);

#endif /* P8_NET_TLS_H */
