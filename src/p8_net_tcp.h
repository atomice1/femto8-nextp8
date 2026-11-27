/**
 * Copyright (C) 2026 Chris January
 *
 * Network TCP interface - transport layer
 */

#ifndef P8_NET_TCP_H
#define P8_NET_TCP_H

#include <stddef.h>
#ifndef _WIN32
#include <sys/types.h>
#endif

/**
 * Look up IP address for a domain name.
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
int net_tcp_connect(const char *remote_ip, unsigned remote_port);

/**
 * Send data over TCP connection.
 *
 * @param data Data to send
 * @param length Number of bytes to send
 * @return 0 on success, -1 on failure (check errno)
 */
int net_tcp_send(const void *data, unsigned length);

/**
 * Receive data from TCP connection.
 *
 * @param data Output buffer for received data
 * @param max_length Maximum bytes to receive
 * @return >0 number of bytes received, 0 on EOF, -1 on failure (check errno)
 */
ssize_t net_tcp_recv(void *data, unsigned max_length);

/**
 * Close TCP connection.
 *
 * @return 0 on success, -1 on failure (check errno)
 */
int net_tcp_close(void);

/**
 * Get the TCP socket file descriptor.
 * This is used by the TLS layer to get the socket for SSL_set_fd.
 *
 * @return socket file descriptor, or -1 if not connected
 */
int net_tcp_get_fd(void);

#endif /* P8_NET_TCP_H */
