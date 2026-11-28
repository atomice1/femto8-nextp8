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

/* Receive state, kept between net_tcp_recv calls */
static unsigned char overflow_buffer[8192];
static size_t overflow_len = 0;
static size_t overflow_pos = 0;
static bool pending_eof = false;  /* Connection closed, need to report EOF */

/*
 * Raw receive buffer in front of the +IPD parser.
 *
 * The FPGA's ESP UART has only a 1024-byte RX FIFO.  During a TLS
 * handshake mbedTLS reads the first record and then spends seconds on
 * key exchange arithmetic without calling recv, while the rest of the
 * server's flight (several KB) arrives from the ESP.  Without this
 * buffer, the FIFO overflows, bytes are lost and the +IPD framing goes
 * out of sync.  After each net_tcp_recv, esp_drain() moves everything
 * the ESP sends into this buffer until the line has been quiet for
 * DRAIN_GAP_US; the parser reads from it before reading the UART.
 */
#define RX_RING_SIZE 16384
#define DRAIN_GAP_US 50000  /* 50 ms */

static unsigned char rx_ring[RX_RING_SIZE];
static size_t rx_head = 0;   /* next byte to read */
static size_t rx_count = 0;  /* bytes in the buffer */
static size_t rx_high_water = 0;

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
    return _esp_read_byte(ch, timeout_us);
}

/* Move bytes from the UART into the buffer until the ESP goes quiet. */
static void esp_drain(void)
{
    size_t drained = 0;
    unsigned char ch;

    while (rx_count < RX_RING_SIZE) {
        if (_esp_read_byte(&ch, DRAIN_GAP_US) < 0)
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
    overflow_len = 0;
    overflow_pos = 0;
    pending_eof = false;
    rx_head = 0;
    rx_count = 0;
}

int net_lookup_domain(const char *domain_name, char *ip_address, size_t ip_address_len)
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

int net_tcp_connect(const char *remote_ip, unsigned remote_port)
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

/* Maximum payload of a single AT+CIPSEND */
#define CIPSEND_MAX_LEN 2048

int net_tcp_send(const void *data, unsigned length)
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

static ssize_t net_tcp_recv_inner(void *data, unsigned max_length)
{
    unsigned char *ptr = (unsigned char *)data;
    size_t received = 0;

    if (!connection_active) {
        errno = ENOTCONN;
        return -1;
    }

    /* First, copy any buffered overflow data from previous call */
    if (overflow_pos < overflow_len) {
        size_t available = overflow_len - overflow_pos;
        size_t to_copy = (available < max_length) ? available : max_length;
        memcpy(ptr, overflow_buffer + overflow_pos, to_copy);
        overflow_pos += to_copy;
        received = to_copy;

        /* Reset buffer if fully consumed */
        if (overflow_pos >= overflow_len) {
            overflow_pos = 0;
            overflow_len = 0;
        }

        /* If we've filled the caller's buffer, return now */
        if (received >= max_length) {
            return received;
        } else {
            assert(overflow_len == 0);
        }
        /* Otherwise continue reading to fill the rest of the buffer */
    }

    /* If we have a pending EOF and no buffered data, return 0 now */
    if (pending_eof) {
        if (received == 0) {
            connection_active = false;
            pending_eof = false;
        }
        return received;
    }

    /* State machine to find +IPD,<length>: pattern */
    uint64_t start_time = MMIO_REG64(_UTIMER_1MHZ);
    enum { LOOKING_FOR_PLUS, LOOKING_FOR_I, LOOKING_FOR_P, LOOKING_FOR_D, LOOKING_FOR_COMMA,
           READING_LENGTH, READING_DATA } state = LOOKING_FOR_PLUS;
    unsigned data_len = 0;
    unsigned data_read = 0;  /* Bytes read from current +IPD message */
    int closed_pos = 0;
    bool expect_separator = false;

    while (1) {
        uint64_t elapsed = MMIO_REG64(_UTIMER_1MHZ) - start_time;
        if (elapsed >= AT_TIMEOUT_US) {
            /* No more data available - this is not an error for recv.
             * Return whatever has been received so far. */
            NET_TRACE("timeout: state %d, data_len %u, data_read %u, received %lu",
                      (int)state, data_len, data_read, (unsigned long)received);
            return received;
        }

        unsigned char ch;
        if (esp_get_byte(&ch, AT_TIMEOUT_US - elapsed) < 0) {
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
        if (state != READING_DATA && closed_pos < 6) {
            const char *closed = "CLOSED";
            if (ch == closed[closed_pos]) {
                closed_pos++;
                if (closed_pos == 6) {
                    NET_TRACE("CLOSED, received %lu", (unsigned long)received);
                    if (received > 0)
                        pending_eof = true;
                    else
                        connection_active = false;
                    assert(overflow_pos == 0);
                    return received;
                }
            } else {
                closed_pos = (ch == 'C') ? 1 : 0;
            }
        }

        /* State machine for +IPD,<len>: */
        switch (state) {
            case LOOKING_FOR_PLUS:
                if (ch == '+') state = LOOKING_FOR_I;
                break;
            case LOOKING_FOR_I:
                if (ch == 'I') state = LOOKING_FOR_P;
                else if (ch == '+') state = LOOKING_FOR_I;
                else state = LOOKING_FOR_PLUS;
                break;
            case LOOKING_FOR_P:
                if (ch == 'P') state = LOOKING_FOR_D;
                else if (ch == '+') state = LOOKING_FOR_I;
                else state = LOOKING_FOR_PLUS;
                break;
            case LOOKING_FOR_D:
                if (ch == 'D') state = LOOKING_FOR_COMMA;
                else if (ch == '+') state = LOOKING_FOR_I;
                else state = LOOKING_FOR_PLUS;
                break;
            case LOOKING_FOR_COMMA:
                if (ch == ',') {
                    state = READING_LENGTH;
                    data_len = 0;
                } else if (ch == '+') {
                    state = LOOKING_FOR_I;
                } else {
                    state = LOOKING_FOR_PLUS;
                }
                break;
            case READING_LENGTH:
                if (ch >= '0' && ch <= '9') {
                    data_len = data_len * 10 + (ch - '0');
                } else if (ch == ':') {
                    if (data_len == 0) {
                        errno = EIO;
                        return -1;
                    }
                    state = READING_DATA;
                    NET_TRACE("+IPD,%u", data_len);
                    data_read = 0;  /* Reset for new message */
                    closed_pos = 0;
                } else {
                    state = LOOKING_FOR_PLUS;
                }
                break;
            case READING_DATA:
                if (received < max_length) {
                    ptr[received++] = ch;
                    data_read++;
                } else if (overflow_len < sizeof(overflow_buffer)) {
                    /* Caller's buffer is full, save to overflow buffer */
                    overflow_buffer[overflow_len++] = ch;
                    data_read++;
                } else {
                    /* Both buffers full - this is an error */
                    errno = ENOBUFS;
                    return -1;
                }

                if (data_read >= data_len) {
                    expect_separator = true;
                    /* Check if we have read enough data */
                    if (received >= max_length) {
                        /* Buffer is full, return what we have (overflow will be returned next call) */
                        assert(overflow_pos == 0);
                        return received;
                    }

                    /* Reset state variables after completing a message */
                    state = LOOKING_FOR_PLUS;
                    data_len = 0;
                    data_read = 0;
                    start_time = MMIO_REG64(_UTIMER_1MHZ);  /* Reset timeout for next message */
                }
                break;
        }
    }
}

ssize_t net_tcp_recv(void *data, unsigned max_length)
{
    ssize_t ret = net_tcp_recv_inner(data, max_length);
    int saved_errno = errno;

    NET_TRACE("recv(%u) -> %ld", max_length, (long)ret);

    /* Keep the ESP's RX FIFO from overflowing while the caller is busy */
    if (connection_active || pending_eof)
        esp_drain();

    errno = saved_errno;
    return ret;
}

int net_tcp_close(void)
{
    if (!connection_active) {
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
    return 0;
}

#endif /* ENABLE_BBS_DOWNLOAD */
