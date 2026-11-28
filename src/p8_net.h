/**
 * Copyright (C) 2026 Chris January
 *
 * Network interface - thin dispatch layer for mbedTLS/OpenSSL mode
 *
 * This provides the public API that dispatches to TCP or TLS based on connection type.
 * When USE_MBEDTLS is defined, this layer wraps TCP with mbedTLS encryption.
 * When USE_OPENSSL is defined, this layer wraps TCP with OpenSSL encryption.
 */

#ifndef P8_NET_H
#define P8_NET_H

#include <stddef.h>
#ifndef _WIN32
#include <sys/types.h>
#endif

/**
 * Look up IP address for a domain name.
 * This is implemented in the TCP layer (p8_net_esp.c or p8_net_sockets.c).
 *
 * @param domain_name Domain name to resolve
 * @param ip_address Output buffer for IP address string
 * @param ip_address_len Size of ip_address buffer
 * @return 0 on success, -1 on failure (check errno)
 */
int net_lookup_domain(const char *domain_name, char *ip_address, size_t ip_address_len);

/**
 * Connect TCP connection to remote host.
 *
 * @param remote_ip Remote IP address
 * @param remote_port Remote port number
 * @return 0 on success, -1 on failure (check errno)
 */
int net_connect_tcp(const char *remote_ip, unsigned remote_port);

/**
 * Connect TLS/SSL connection to remote host.
 * This wraps a TCP connection with TLS encryption.
 *
 * @param remote_ip Remote IP address
 * @param remote_port Remote port number
 * @param hostname Hostname for SNI (Server Name Indication)
 * @return 0 on success, -1 on failure (check errno)
 */
int net_connect_ssl(const char *remote_ip, unsigned remote_port, const char *hostname);

/**
 * Send data over the current connection (TCP or TLS).
 *
 * @param data Data to send
 * @param length Number of bytes to send
 * @return 0 on success, -1 on failure (check errno)
 */
int net_send(const void *data, unsigned length);

/**
 * Receive data from the current connection (TCP or TLS).
 *
 * @param data Output buffer for received data
 * @param max_length Maximum bytes to receive
 * @return >0 number of bytes received, 0 on EOF, -1 on failure (check errno)
 */
ssize_t net_recv(void *data, unsigned max_length);

/**
 * Progress callback: called with the number of bytes received from the
 * network since the previous call (roughly every 2 KB, and once more with
 * the remainder when the connection is closed).  The count is of raw
 * transport bytes, including TLS and protocol overhead.
 */
typedef void (*net_progress_fn)(size_t bytes, void *user_data);

/**
 * Set (or with NULL, clear) the progress callback for received data.
 * Implemented by the TCP layer (p8_net_esp.c or p8_net_sockets.c).
 */
void net_set_progress_callback(net_progress_fn fn, void *user_data);

/**
 * Close the current connection (TCP or TLS).
 *
 * @return 0 on success, -1 on failure (check errno)
 */
int net_close(void);

#endif /* P8_NET_H */
