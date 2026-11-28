/**
 * Copyright (C) 2026 Chris January
 *
 * Network interface for ESP8266 via AT commands (nextp8 platform)
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "p8_emu.h"
#include "p8_net.h"
#include "p8_net_trace.h"

#ifdef NEXTP8

#include "mmio.h"
#include "nextp8.h"

/* AT command timeout (in microseconds) */
#define AT_TIMEOUT_US 5000000  /* 5 seconds */

/* Buffer sizes */
#define AT_RESPONSE_BUF_SIZE 512
#define AT_COMMAND_BUF_SIZE  256

/* Connection state */
static bool connection_active = false;

/*
 * Receive path.
 *
 * The FPGA's ESP UART has only a 1024-byte RX FIFO and the ESP has no flow
 * control.  During a TLS handshake mbedTLS reads the first record and then
 * spends seconds on key exchange arithmetic without calling recv, while the
 * rest of the server's flight (several KB) arrives from the ESP.  To keep
 * the FIFO from overflowing, after each net_tcp_recv esp_drain() moves
 * everything the ESP sends into rx_ring until the line has been quiet for
 * DRAIN_GAP_US.
 *
 * rx_ring holds the raw byte stream from the ESP ("+IPD,<len>:<data>",
 * "CLOSED", etc.).  The +IPD parser reads from it before reading the UART,
 * and its state is kept between calls: when the caller's buffer fills in
 * the middle of a message, the rest of the payload simply stays in the
 * ring (or the UART) for the next call.
 */
#define RX_RING_SIZE 32768
#define DRAIN_GAP_US 50000  /* 50 ms */

static unsigned char rx_ring[RX_RING_SIZE];
static size_t rx_head = 0;   /* next byte to read */
static size_t rx_count = 0;  /* bytes in the buffer */
static size_t rx_high_water = 0;

/* +IPD parser state */
typedef enum {
    LOOKING_FOR_PLUS, LOOKING_FOR_I, LOOKING_FOR_P, LOOKING_FOR_D, LOOKING_FOR_COMMA,
    READING_LENGTH, READING_DATA
} ipd_state_t;

static ipd_state_t ipd_state = LOOKING_FOR_PLUS;
static unsigned ipd_data_len = 0;   /* payload length of the current message */
static unsigned ipd_data_read = 0;  /* payload bytes of it consumed so far */
static int closed_pos = 0;          /* progress matching "CLOSED" */
static bool expect_separator = false;
static bool pending_eof = false;    /* Connection closed, need to report EOF */

/*
 * Progress reporting.  The BSP counts every byte received from the ESP in
 * _esp_rx_bytes, including AT command replies read inside the BSP (DNS,
 * CONNECT, SEND OK, ...), so progress covers the whole download.
 */
#define PROGRESS_INTERVAL 2048

static net_progress_fn progress_fn = NULL;
static void *progress_user_data = NULL;
static uint32_t progress_reported;  /* _esp_rx_bytes at the last report */

void net_set_progress_callback(net_progress_fn fn, void *user_data)
{
    progress_fn = fn;
    progress_user_data = user_data;
    progress_reported = _esp_rx_bytes;
}

/* Report bytes received since the last report: once PROGRESS_INTERVAL
   have accumulated, or (force) whenever any have. */
static void progress_report(bool force)
{
    uint32_t bytes = _esp_rx_bytes - progress_reported;

    if (!progress_fn || bytes == 0 || (!force && bytes < PROGRESS_INTERVAL))
        return;
    progress_reported += bytes;
    progress_fn(bytes, progress_user_data);
}

/* Read one byte from the ESP UART, reporting progress as it goes. */
static int esp_uart_read(unsigned char *ch, unsigned timeout_us)
{
    if (_esp_read_byte(ch, timeout_us) < 0)
        return -1;
    progress_report(false);
    return 0;
}

static void ring_push(unsigned char ch)
{
    rx_ring[(rx_head + rx_count) % RX_RING_SIZE] = ch;
    rx_count++;
    if (rx_count > rx_high_water)
        rx_high_water = rx_count;
}

/* Get the next received byte: buffered bytes first, then the UART. */
static int esp_get_byte(unsigned char *ch, unsigned timeout_us)
{
    if (rx_count > 0) {
        *ch = rx_ring[rx_head];
        rx_head = (rx_head + 1) % RX_RING_SIZE;
        rx_count--;
        return 0;
    }
    return esp_uart_read(ch, timeout_us);
}

/* Move bytes from the UART into the buffer until the ESP goes quiet. */
static void esp_drain(void)
{
    size_t drained = 0;
    unsigned char ch;

    while (rx_count < RX_RING_SIZE) {
        if (esp_uart_read(&ch, DRAIN_GAP_US) < 0)
            break;
        ring_push(ch);
        drained++;
    }
    if (drained > 0 || rx_count == RX_RING_SIZE) {
        NET_TRACE("drained %lu, buffered %lu (max %lu)%s",
                  (unsigned long)drained, (unsigned long)rx_count,
                  (unsigned long)rx_high_water,
                  rx_count == RX_RING_SIZE ? " BUFFER FULL" : "");
    }
}

static void reset_recv_state(void)
{
    rx_head = 0;
    rx_count = 0;
    ipd_state = LOOKING_FOR_PLUS;
    ipd_data_len = 0;
    ipd_data_read = 0;
    closed_pos = 0;
    expect_separator = false;
    pending_eof = false;
}

static int net_lookup_domain_inner(const char *domain_name, char *ip_address, size_t ip_address_len)
{
    char cmd[AT_COMMAND_BUF_SIZE];
    char response[AT_RESPONSE_BUF_SIZE];

    if (_esp_init() < 0) {
        return -1;
    }

    if (ip_address_len == 0)
        return 0;

    ip_address[0] = '\0';

    /* Send DNS query: AT+CIPDOMAIN="domain" */
    snprintf(cmd, sizeof(cmd), "AT+CIPDOMAIN=\"%s\"\r\n", domain_name);

    if (_esp_write_string(cmd) < 0) {
        return -1;
    }

    /* Read response: +CIPDOMAIN:<IP address> */
    uint64_t start_time = MMIO_REG64(_UTIMER_1MHZ);

    while (1) {
        uint64_t elapsed = MMIO_REG64(_UTIMER_1MHZ) - start_time;
        if (elapsed >= AT_TIMEOUT_US) {
            errno = ETIMEDOUT;
            return -1;
        }

        if (_esp_read_line(response, sizeof(response), AT_TIMEOUT_US - elapsed) < 0) {
            return -1;
        }

        /* Parse +CIPDOMAIN:<IP> */
        if (strncmp(response, "+CIPDOMAIN:", 11) == 0) {
            const char *ip_start = response + 11;
            size_t ip_len = strlen(ip_start);

            if (ip_len >= ip_address_len) {
                errno = EOVERFLOW;
                return -1;
            }

            strcpy(ip_address, ip_start);
        }

        if (strcmp(response, "OK") == 0) {
            break;
        }

        if (strcmp(response, "ERROR") == 0 || strcmp(response, "FAIL") == 0) {
            fprintf(stderr, "net_lookup_domain: failed to resolve domain '%s'\n", domain_name);
            errno = EINVAL;
            return -1;
        }
    }

    return 0;
}

static int net_tcp_connect_inner(const char *remote_ip, unsigned remote_port)
{
    char cmd[AT_COMMAND_BUF_SIZE];

    if (connection_active) {
        errno = EISCONN;
        return -1;
    }

    if (_esp_init() < 0) {
        return -1;
    }

    /* AT+CIPSTART="TCP","<IP>",<port> */
    snprintf(cmd, sizeof(cmd), "AT+CIPSTART=\"TCP\",\"%s\",%u", remote_ip, remote_port);

    if (_esp_send_at_command(cmd, "CONNECT", AT_TIMEOUT_US) < 0) {
        errno = ECONNREFUSED;
        return -1;
    }

    reset_recv_state();
    connection_active = true;
    return 0;
}

/* The AT exchanges below are read inside the BSP; report the bytes they
   received as soon as each one completes, so progress moves while
   connecting. */
int net_lookup_domain(const char *domain_name, char *ip_address, size_t ip_address_len)
{
    int ret = net_lookup_domain_inner(domain_name, ip_address, ip_address_len);
    int saved_errno = errno;
    progress_report(true);
    errno = saved_errno;
    return ret;
}

int net_tcp_connect(const char *remote_ip, unsigned remote_port)
{
    int ret = net_tcp_connect_inner(remote_ip, remote_port);
    int saved_errno = errno;
    progress_report(true);
    errno = saved_errno;
    return ret;
}

/* Maximum payload of a single AT+CIPSEND */
#define CIPSEND_MAX_LEN 2048

static int net_tcp_send_inner(const void *data, unsigned length)
{
    char cmd[AT_COMMAND_BUF_SIZE];
    const unsigned char *ptr = (const unsigned char *)data;

    if (!connection_active) {
        errno = ENOTCONN;
        return -1;
    }

    while (length > 0) {
        unsigned chunk = length < CIPSEND_MAX_LEN ? length : CIPSEND_MAX_LEN;

        /* AT+CIPSEND=<length> */
        snprintf(cmd, sizeof(cmd), "AT+CIPSEND=%u", chunk);

        if (_esp_write_string(cmd) < 0) {
            return -1;
        }
        if (_esp_write_string("\r\n") < 0) {
            return -1;
        }

        /* Wait for ">" prompt */
        if (_esp_wait_for_prompt(">", AT_TIMEOUT_US) < 0) {
            return -1;
        }

        /* Send data */
        for (unsigned i = 0; i < chunk; i++) {
            if (_esp_write_byte(ptr[i]) < 0) {
                return -1;
            }
        }

        /* Wait for SEND OK.  (Don't send anything else: an extra "\r\n"
           here is taken as a new command and answered with "busy s...".) */
        if (_esp_wait_for_response("SEND OK", AT_TIMEOUT_US) < 0) {
            NET_TRACE("no SEND OK, errno %d", errno);
            return -1;
        }

        ptr += chunk;
        length -= chunk;
    }

    return 0;
}

int net_tcp_send(const void *data, unsigned length)
{
    int ret = net_tcp_send_inner(data, length);
    int saved_errno = errno;
    progress_report(true);
    errno = saved_errno;
    return ret;
}

static ssize_t net_tcp_recv_inner(void *data, unsigned max_length)
{
    unsigned char *ptr = (unsigned char *)data;
    size_t received = 0;

    if (!connection_active) {
        errno = ENOTCONN;
        return -1;
    }

    /* The remote end closed the link after the last data was returned */
    if (pending_eof) {
        connection_active = false;
        pending_eof = false;
        return 0;
    }

    if (max_length == 0)
        return 0;

    uint64_t start_time = MMIO_REG64(_UTIMER_1MHZ);

    while (1) {
        /* Return once we have data and nothing more is buffered between
           messages; the caller will call again for more. */
        if (received > 0 && ipd_state != READING_DATA && rx_count == 0)
            return received;

        uint64_t elapsed = MMIO_REG64(_UTIMER_1MHZ) - start_time;
        if (elapsed >= AT_TIMEOUT_US) {
            /* No more data available - this is not an error for recv.
             * Return whatever has been received so far. */
            NET_TRACE("timeout: state %d, data_len %u, data_read %u, received %lu",
                      (int)ipd_state, ipd_data_len, ipd_data_read, (unsigned long)received);
            return received;
        }

        unsigned char ch;
        if (esp_get_byte(&ch, AT_TIMEOUT_US - elapsed) < 0) {
            continue;
        }

        if (ipd_state == READING_DATA) {
            ptr[received++] = ch;
            if (++ipd_data_read >= ipd_data_len) {
                /* Message complete */
                ipd_state = LOOKING_FOR_PLUS;
                expect_separator = true;
                start_time = MMIO_REG64(_UTIMER_1MHZ);  /* Reset timeout for next message */
            }
            if (received >= max_length)
                return received;  /* the rest of the message waits for the next call */
            continue;
        }

        /* Between +IPD messages only CR/LF and the start of "+IPD" or
           "CLOSED" are expected; anything else means lost bytes. */
        if (expect_separator) {
            if (ch == '+' || ch == 'C') {
                expect_separator = false;
            } else if (ch != '\r' && ch != '\n') {
                NET_TRACE("DESYNC: byte 0x%02x after +IPD payload", ch);
                expect_separator = false;
            }
        }

        /* Check for CLOSED pattern in parallel (only between +IPD messages:
         * the payload itself may legitimately contain "CLOSED") */
        {
            static const char closed[] = "CLOSED";
            if (ch == (unsigned char)closed[closed_pos]) {
                if (++closed_pos == 6) {
                    NET_TRACE("CLOSED, received %lu", (unsigned long)received);
                    closed_pos = 0;
                    if (received > 0)
                        pending_eof = true;
                    else
                        connection_active = false;
                    return received;
                }
            } else {
                closed_pos = (ch == 'C') ? 1 : 0;
            }
        }

        /* State machine for +IPD,<len>: */
        switch (ipd_state) {
            case LOOKING_FOR_PLUS:
                if (ch == '+') ipd_state = LOOKING_FOR_I;
                break;
            case LOOKING_FOR_I:
                if (ch == 'I') ipd_state = LOOKING_FOR_P;
                else if (ch == '+') ipd_state = LOOKING_FOR_I;
                else ipd_state = LOOKING_FOR_PLUS;
                break;
            case LOOKING_FOR_P:
                if (ch == 'P') ipd_state = LOOKING_FOR_D;
                else if (ch == '+') ipd_state = LOOKING_FOR_I;
                else ipd_state = LOOKING_FOR_PLUS;
                break;
            case LOOKING_FOR_D:
                if (ch == 'D') ipd_state = LOOKING_FOR_COMMA;
                else if (ch == '+') ipd_state = LOOKING_FOR_I;
                else ipd_state = LOOKING_FOR_PLUS;
                break;
            case LOOKING_FOR_COMMA:
                if (ch == ',') {
                    ipd_state = READING_LENGTH;
                    ipd_data_len = 0;
                } else if (ch == '+') {
                    ipd_state = LOOKING_FOR_I;
                } else {
                    ipd_state = LOOKING_FOR_PLUS;
                }
                break;
            case READING_LENGTH:
                if (ch >= '0' && ch <= '9') {
                    ipd_data_len = ipd_data_len * 10 + (ch - '0');
                } else if (ch == ':') {
                    if (ipd_data_len == 0) {
                        ipd_state = LOOKING_FOR_PLUS;
                        errno = EIO;
                        return -1;
                    }
                    NET_TRACE("+IPD,%u", ipd_data_len);
                    ipd_state = READING_DATA;
                    ipd_data_read = 0;
                    closed_pos = 0;
                } else {
                    ipd_state = LOOKING_FOR_PLUS;
                }
                break;
            case READING_DATA:
                break;  /* handled above */
        }
    }
}

ssize_t net_tcp_recv(void *data, unsigned max_length)
{
    ssize_t ret = net_tcp_recv_inner(data, max_length);
    int saved_errno = errno;

    NET_TRACE("recv(%u) -> %ld", max_length, (long)ret);

    /* Keep the ESP's RX FIFO from overflowing while the caller is busy.
       Nothing more can arrive once the link has closed. */
    if (connection_active && !pending_eof)
        esp_drain();

    errno = saved_errno;
    return ret;
}

int net_tcp_close(void)
{
    if (!connection_active) {
        /* Report any bytes not yet passed to the progress callback */
        progress_report(true);
        errno = ENOTCONN;
        return -1;
    }

    /* AT+CIPCLOSE, unless the remote end has already closed the link
     * (net_tcp_recv saw "CLOSED" but the caller stopped before reading
     * the EOF). */
    if (!pending_eof) {
        if (_esp_send_at_command("AT+CIPCLOSE", "CLOSED", AT_TIMEOUT_US) == 0)
            _esp_wait_for_response("OK", AT_TIMEOUT_US);
    }

    reset_recv_state();
    connection_active = false;

    /* Report any bytes not yet passed to the progress callback, including
       the reply to AT+CIPCLOSE */
    progress_report(true);
    return 0;
}

#endif /* ENABLE_BBS_DOWNLOAD */
