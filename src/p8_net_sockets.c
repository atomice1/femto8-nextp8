/**
 * Copyright (C) 2026 Chris January
 *
 * Network TCP interface for POSIX sockets (Linux/Mac) and Winsock (Windows)
 */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "p8_emu.h"
#include "p8_net.h"
#include "p8_net_tcp.h"

#if defined(ENABLE_BBS_DOWNLOAD) && !defined(NEXTP8)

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

/* Connection state */
static int sockfd = -1;

/* Progress reporting: bytes received since the last callback */
#define PROGRESS_INTERVAL 2048

static net_progress_fn progress_fn = NULL;
static void *progress_user_data = NULL;
static size_t progress_bytes = 0;

void net_set_progress_callback(net_progress_fn fn, void *user_data)
{
    progress_fn = fn;
    progress_user_data = user_data;
    progress_bytes = 0;
}

static void progress_flush(void)
{
    if (progress_fn && progress_bytes > 0)
        progress_fn(progress_bytes, progress_user_data);
    progress_bytes = 0;
}

/* Initialize the socket library (called before any socket call) */
static void net_sockets_init(void)
{
#ifdef _WIN32
    static bool initialized = false;
    if (!initialized) {
        WSADATA wsa_data;
        if (WSAStartup(MAKEWORD(2, 2), &wsa_data) == 0)
            initialized = true;
    }
#endif
}

int net_lookup_domain(const char *domain_name, char *ip_address, size_t ip_address_len)
{
    struct addrinfo hints, *res;
    int status;

    net_sockets_init();

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    status = getaddrinfo(domain_name, NULL, &hints, &res);
    if (status != 0) {
        fprintf(stderr, "net_lookup_domain: getaddrinfo failed for '%s': %s\n", domain_name, gai_strerror(status));
        errno = EINVAL;
        return -1;
    }

    struct sockaddr_in *ipv4 = NULL;
    const char *ip = NULL;

    for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
        if (rp->ai_family == AF_INET) {
            ipv4 = (struct sockaddr_in *)rp->ai_addr;
            break;
        }
    }

    if (!ipv4) {
        fprintf(stderr, "net_lookup_domain: no IPv4 address found for '%s'\n", domain_name);
        freeaddrinfo(res);
        errno = EAFNOSUPPORT;
        return -1;
    }

    ip = inet_ntoa(ipv4->sin_addr);

    if (strlen(ip) + 1 > ip_address_len) {
        freeaddrinfo(res);
        errno = EOVERFLOW;
        return -1;
    }

    strcpy(ip_address, ip);
    freeaddrinfo(res);

    return 0;
}

int net_tcp_connect(const char *remote_ip, unsigned remote_port)
{
    struct sockaddr_in server_addr;

    if (sockfd >= 0) {
        errno = EISCONN;
        return -1;
    }

    net_sockets_init();

    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        return -1;
    }

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(remote_port);

    if (inet_pton(AF_INET, remote_ip, &server_addr.sin_addr) <= 0) {
        close(sockfd);
        sockfd = -1;
        fprintf(stderr, "net_tcp_connect: invalid IP address '%s'\n", remote_ip);
        errno = EINVAL;
        return -1;
    }

    if (connect(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        close(sockfd);
        sockfd = -1;
        return -1;
    }

    return 0;
}

int net_tcp_send(const void *data, unsigned length)
{
    if (sockfd < 0) {
        errno = ENOTCONN;
        return -1;
    }

    ssize_t sent = 0;
    const unsigned char *ptr = (const unsigned char *)data;

    while (sent < length) {
        ssize_t n;

        n = send(sockfd, (const void *) ptr + sent, length - sent, 0);
        if (n < 0) {
            return -1;
        }

        sent += n;
    }

    return 0;
}

ssize_t net_tcp_recv(void *data, unsigned max_length)
{
    if (sockfd < 0) {
        errno = ENOTCONN;
        return -1;
    }

    ssize_t n;

    n = recv(sockfd, data, max_length, 0);
    if (n < 0) {
        return -1;
    }

    if (progress_fn) {
        progress_bytes += (size_t)n;
        if (progress_bytes >= PROGRESS_INTERVAL)
            progress_flush();
    }

    return n;
}

int net_tcp_close(void)
{
    /* Report any bytes not yet passed to the progress callback */
    progress_flush();

    if (sockfd < 0) {
        errno = ENOTCONN;
        return -1;
    }

    close(sockfd);
    sockfd = -1;

    return 0;
}

int net_tcp_get_fd(void)
{
    return sockfd;
}

#endif
