/*
 * Developer : sai
 * File      : tftp_client.c
 * Project   : RFC 1350 TFTP Server & Client
 * Date      : 2025-10-13
 *
 * Interactive TFTP client with shell-like prompt.
 * Supported commands: connect, get, put, mode, bye, quit.
 */

#include "tftp_common.h"
#include <stdarg.h>
#include <ctype.h>

/* ── Client state ────────────────────────────────────────────────────────── */
static char   g_server_ip[64]  = {0};
static int    g_connected       = 0;
static char   g_mode[16]        = "octet";
static int    g_sock            = -1;
static struct sockaddr_in g_srv_addr;

/* ── Logging (client reuses server's shared declaration) ─────────────────── */
void tftp_log(const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%s] ", tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ── Send error (client reuses server's shared declaration) ──────────────── */
void tftp_send_error(int sockfd, struct sockaddr_in *dest,
                     uint16_t errcode, const char *errmsg)
{
    tftp_error_t pkt;
    pkt.opcode  = htons(OP_ERROR);
    pkt.errcode = htons(errcode);
    strncpy(pkt.errmsg, errmsg, sizeof(pkt.errmsg) - 1);
    pkt.errmsg[sizeof(pkt.errmsg) - 1] = '\0';
    size_t len = 4 + strlen(pkt.errmsg) + 1;
    sendto(sockfd, &pkt, len, 0, (struct sockaddr *)dest, sizeof(*dest));
}

/* ── Receive with timeout ────────────────────────────────────────────────── */
ssize_t tftp_recv_packet(int sockfd, tftp_packet_t *pkt,
                         struct sockaddr_in *from, socklen_t *fromlen,
                         int timeout_sec)
{
    struct timeval tv;
    tv.tv_sec  = timeout_sec;
    tv.tv_usec = 0;
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return recvfrom(sockfd, pkt->raw, sizeof(pkt->raw), 0,
                    (struct sockaddr *)from, fromlen);
}

/* ── Build a RRQ/WRQ packet and return its byte length ───────────────────── */
static size_t build_rwrq(uint8_t *buf, size_t bufsz,
                         uint16_t opcode,
                         const char *filename, const char *mode)
{
    size_t pos = 0;
    buf[pos++] = (uint8_t)(opcode >> 8);
    buf[pos++] = (uint8_t)(opcode & 0xFF);
    size_t flen = strlen(filename);
    if (pos + flen + 1 > bufsz) return 0;
    memcpy(buf + pos, filename, flen + 1);
    pos += flen + 1;
    size_t mlen = strlen(mode);
    if (pos + mlen + 1 > bufsz) return 0;
    memcpy(buf + pos, mode, mlen + 1);
    pos += mlen + 1;
    return pos;
}

/* ── GET: download a file from the server ────────────────────────────────── */
static void cmd_get(const char *filename)
{
    if (!g_connected) { printf("Not connected. Use: connect <ip>\n"); return; }

    uint8_t reqbuf[TFTP_PACKET_MAX];
    size_t  reqlen = build_rwrq(reqbuf, sizeof(reqbuf),
                                OP_RRQ, filename, g_mode);
    if (reqlen == 0) { printf("Filename too long\n"); return; }

    sendto(g_sock, reqbuf, reqlen, 0,
           (struct sockaddr *)&g_srv_addr, sizeof(g_srv_addr));

    FILE *fp = fopen(filename, "wb");
    if (!fp) { perror("fopen"); return; }

    uint16_t expected_block = 1;

    for (;;) {
        tftp_packet_t pkt;
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        ssize_t rlen = tftp_recv_packet(g_sock, &pkt, &from, &fromlen,
                                        TFTP_TIMEOUT_SEC);
        if (rlen < 0) {
            printf("Timeout waiting for data.\n");
            break;
        }
        uint16_t op = ntohs(pkt.opcode);

        if (op == OP_ERROR) {
            printf("Server error %u: %s\n",
                   ntohs(pkt.error.errcode), pkt.error.errmsg);
            break;
        }
        if (op != OP_DATA) {
            printf("Unexpected opcode %u\n", op);
            break;
        }

        uint16_t block = ntohs(pkt.data.block);
        ssize_t  dlen  = rlen - 4;

        if (block == expected_block) {
            fwrite(pkt.data.data, 1, (size_t)dlen, fp);

            tftp_ack_t ack;
            ack.opcode = htons(OP_ACK);
            ack.block  = htons(block);
            sendto(g_sock, &ack, sizeof(ack), 0,
                   (struct sockaddr *)&from, fromlen);

            if (dlen < TFTP_DATA_SIZE) {
                printf("Received '%s' successfully.\n", filename);
                break;
            }
            expected_block++;
        }
    }
    fclose(fp);
}

/* ── PUT: upload a file to the server ────────────────────────────────────── */
static void cmd_put(const char *filename)
{
    if (!g_connected) { printf("Not connected. Use: connect <ip>\n"); return; }

    FILE *fp = fopen(filename, "rb");
    if (!fp) { printf("File '%s' not found.\n", filename); return; }

    uint8_t reqbuf[TFTP_PACKET_MAX];
    size_t  reqlen = build_rwrq(reqbuf, sizeof(reqbuf),
                                OP_WRQ, filename, g_mode);
    sendto(g_sock, reqbuf, reqlen, 0,
           (struct sockaddr *)&g_srv_addr, sizeof(g_srv_addr));

    /* Wait for ACK(0) */
    tftp_packet_t pkt;
    struct sockaddr_in srv_tid_addr;
    socklen_t slen = sizeof(srv_tid_addr);
    ssize_t rlen = tftp_recv_packet(g_sock, &pkt, &srv_tid_addr, &slen,
                                    TFTP_TIMEOUT_SEC);
    if (rlen < 0 || ntohs(pkt.opcode) != OP_ACK ||
        ntohs(pkt.ack.block) != 0) {
        printf("No ACK(0) from server.\n");
        fclose(fp);
        return;
    }

    uint16_t block = 1;
    uint8_t  databuf[TFTP_DATA_SIZE];
    int retries;

    for (;;) {
        ssize_t nread = (ssize_t)fread(databuf, 1, TFTP_DATA_SIZE, fp);

        tftp_data_t dpkt;
        dpkt.opcode = htons(OP_DATA);
        dpkt.block  = htons(block);
        memcpy(dpkt.data, databuf, (size_t)nread);
        size_t pkt_len = 4 + (size_t)nread;

        retries = 0;
        int acked = 0;
        while (retries < TFTP_MAX_RETRY && !acked) {
            sendto(g_sock, &dpkt, pkt_len, 0,
                   (struct sockaddr *)&srv_tid_addr, slen);

            tftp_packet_t resp;
            struct sockaddr_in from2;
            socklen_t fl2 = sizeof(from2);
            ssize_t rl2 = tftp_recv_packet(g_sock, &resp, &from2, &fl2,
                                           TFTP_TIMEOUT_SEC);
            if (rl2 < 0) { retries++; continue; }
            if (ntohs(resp.opcode) == OP_ACK &&
                ntohs(resp.ack.block) == block)
                acked = 1;
        }
        if (!acked) { printf("Transfer failed.\n"); break; }
        if (nread < TFTP_DATA_SIZE) {
            printf("Sent '%s' successfully.\n", filename);
            break;
        }
        block++;
    }
    fclose(fp);
}

/* ── Print help ──────────────────────────────────────────────────────────── */
static void print_help(void)
{
    printf("Commands:\n");
    printf("  connect <ip>          Connect to TFTP server\n");
    printf("  get <filename>        Download file from server\n");
    printf("  put <filename>        Upload file to server\n");
    printf("  mode <octet|netascii> Set transfer mode (default: octet)\n");
    printf("  bye / quit            Exit the client\n");
    printf("  ?                     Show this help\n");
}

/* ── Main interactive loop ───────────────────────────────────────────────── */
int main(void)
{
    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock < 0) { perror("socket"); return EXIT_FAILURE; }

    /* Bind to ephemeral port */
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family      = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port        = htons(0);
    bind(g_sock, (struct sockaddr *)&local, sizeof(local));

    char line[512];
    printf("tftp client — type '?' for help\n");

    for (;;) {
        printf("tftp> ");
        fflush(stdout);

        if (!fgets(line, sizeof(line), stdin))
            break;

        /* Strip trailing newline */
        size_t llen = strlen(line);
        if (llen > 0 && line[llen - 1] == '\n')
            line[llen - 1] = '\0';

        char cmd[64]  = {0};
        char arg[448] = {0};
        sscanf(line, "%63s %447s", cmd, arg);

        if (cmd[0] == '\0') continue;

        if (strcmp(cmd, "connect") == 0) {
            if (arg[0] == '\0') {
                printf("Usage: connect <ip>\n");
                continue;
            }
            strncpy(g_server_ip, arg, sizeof(g_server_ip) - 1);
            memset(&g_srv_addr, 0, sizeof(g_srv_addr));
            g_srv_addr.sin_family = AF_INET;
            g_srv_addr.sin_port   = htons(TFTP_PORT);
            if (inet_pton(AF_INET, g_server_ip,
                          &g_srv_addr.sin_addr) != 1) {
                printf("Invalid IP address: %s\n", g_server_ip);
                continue;
            }
            g_connected = 1;
            printf("Connected to %s\n", g_server_ip);

        } else if (strcmp(cmd, "get") == 0) {
            if (arg[0] == '\0') { printf("Usage: get <filename>\n"); continue; }
            cmd_get(arg);

        } else if (strcmp(cmd, "put") == 0) {
            if (arg[0] == '\0') { printf("Usage: put <filename>\n"); continue; }
            cmd_put(arg);

        } else if (strcmp(cmd, "mode") == 0) {
            if (strcasecmp(arg, "octet") == 0 ||
                strcasecmp(arg, "netascii") == 0) {
                strncpy(g_mode, arg, sizeof(g_mode) - 1);
                printf("Mode set to %s\n", g_mode);
            } else {
                printf("Unknown mode. Use: octet or netascii\n");
            }

        } else if (strcmp(cmd, "bye") == 0 ||
                   strcmp(cmd, "quit") == 0) {
            printf("Goodbye.\n");
            break;

        } else if (strcmp(cmd, "?") == 0) {
            print_help();

        } else {
            printf("Unknown command '%s'. Type '?' for help.\n", cmd);
        }
    }

    close(g_sock);
    return EXIT_SUCCESS;
}
