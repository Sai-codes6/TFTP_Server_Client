/*
 * Developer : sai
 * File      : tftp_common.h
 * Project   : RFC 1350 TFTP Server & Client
 * Date      : 2025-10-13
 */

#ifndef TFTP_COMMON_H
#define TFTP_COMMON_H

#include <stdint.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <strings.h>

/* ── Opcode constants (RFC 1350 §5) ─────────────────────────────────────── */
#define OP_RRQ   1
#define OP_WRQ   2
#define OP_DATA  3
#define OP_ACK   4
#define OP_ERROR 5

/* ── Error codes (RFC 1350 §5) ───────────────────────────────────────────── */
#define ERR_UNDEF        0
#define ERR_NOTFOUND     1
#define ERR_ACCESS       2
#define ERR_DISKFULL     3
#define ERR_ILLEGALOP    4
#define ERR_UNKNOWNTID   5
#define ERR_FILEEXISTS   6
#define ERR_NOUSER       7

/* ── Protocol constants ──────────────────────────────────────────────────── */
#define TFTP_PORT        69
#define TFTP_DATA_SIZE   512
#define TFTP_PACKET_MAX  (4 + TFTP_DATA_SIZE)  /* header(4) + data(512) */
#define TFTP_TIMEOUT_SEC 5
#define TFTP_MAX_RETRY   5
#define TFTP_TID_BASE    20000

/* ── Mode strings ────────────────────────────────────────────────────────── */
#define MODE_OCTET    "octet"
#define MODE_NETASCII "netascii"

/* ─────────────────────────────────────────────────────────────────────────
 * Packet structures — all multi-byte integer fields stored in network
 * (big-endian) byte order.
 * ───────────────────────────────────────────────────────────────────────── */

/* RRQ / WRQ packet:  opcode(2) | filename | 0 | mode | 0  */
typedef struct __attribute__((packed)) {
    uint16_t opcode;
    char     filename_and_mode[TFTP_PACKET_MAX]; /* null-separated strings */
} tftp_rwrq_t;

/* DATA packet:  opcode(2) | block(2) | data(0-512) */
typedef struct __attribute__((packed)) {
    uint16_t opcode;
    uint16_t block;
    uint8_t  data[TFTP_DATA_SIZE];
} tftp_data_t;

/* ACK packet:   opcode(2) | block(2) */
typedef struct __attribute__((packed)) {
    uint16_t opcode;
    uint16_t block;
} tftp_ack_t;

/* ERROR packet: opcode(2) | errcode(2) | errmsg | 0 */
typedef struct __attribute__((packed)) {
    uint16_t opcode;
    uint16_t errcode;
    char     errmsg[256];
} tftp_error_t;

/* Generic receive buffer */
typedef union {
    uint16_t    opcode;
    tftp_rwrq_t rwrq;
    tftp_data_t data;
    tftp_ack_t  ack;
    tftp_error_t error;
    uint8_t     raw[TFTP_PACKET_MAX + 8];
} tftp_packet_t;

/* ── Shared utility function declarations ────────────────────────────────── */
void     tftp_send_error(int sockfd, struct sockaddr_in *dest,
                         uint16_t errcode, const char *errmsg);
ssize_t  tftp_recv_packet(int sockfd, tftp_packet_t *pkt,
                          struct sockaddr_in *from, socklen_t *fromlen,
                          int timeout_sec);
void     tftp_log(const char *tag, const char *fmt, ...);

#endif /* TFTP_COMMON_H */
