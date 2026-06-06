/*
 * Developer : sai
 * File      : tftp_server.c
 * Project   : RFC 1350 TFTP Server & Client
 * Date      : 2025-10-13
 *
 * Multi-process TFTP server.
 * Binds to port 69, forks a child for every RRQ/WRQ, and assigns each
 * transfer a unique TID starting at port 20000 (incremented atomically
 * through a shared-memory counter).
 */

#include "tftp_common.h"
#include <sys/wait.h>
#include <stdarg.h>
#include <signal.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <ctype.h>

/* ── Global TID counter in shared memory ─────────────────────────────────── */
static uint16_t *g_tid_counter = NULL;

/* ── Signal handler: reap zombie children ────────────────────────────────── */
static void sigchld_handler(int sig)
{
    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;
}

/* ── Logging helper ──────────────────────────────────────────────────────── */
void tftp_log(const char *tag, const char *fmt, ...)
{
    time_t t = time(NULL);
    struct tm *tm_info = localtime(&t);
    char tbuf[32];
    strftime(tbuf, sizeof(tbuf), "%H:%M:%S", tm_info);

    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%s][%s] ", tbuf, tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ── Send an ERROR packet ────────────────────────────────────────────────── */
void tftp_send_error(int sockfd, struct sockaddr_in *dest,
                     uint16_t errcode, const char *errmsg)
{
    tftp_error_t pkt;
    pkt.opcode  = htons(OP_ERROR);
    pkt.errcode = htons(errcode);
    strncpy(pkt.errmsg, errmsg, sizeof(pkt.errmsg) - 1);
    pkt.errmsg[sizeof(pkt.errmsg) - 1] = '\0';
    size_t len = 4 + strlen(pkt.errmsg) + 1;
    sendto(sockfd, &pkt, len, 0,
           (struct sockaddr *)dest, sizeof(*dest));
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

/* ── Convert netascii → octet (LF normalisation) ────────────────────────── */
static size_t netascii_to_octet(uint8_t *buf, size_t len)
{
    size_t out = 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\r' && i + 1 < len && buf[i + 1] == '\n') {
            buf[out++] = '\n';
            i++;
        } else if (buf[i] == '\r' && i + 1 < len && buf[i + 1] == '\0') {
            buf[out++] = '\r';
            i++;
        } else {
            buf[out++] = buf[i];
        }
    }
    return out;
}

/* ── Handle a Read Request (RRQ) in child process ────────────────────────── */
static void handle_rrq(int child_sock, struct sockaddr_in *client,
                       const char *filename, const char *mode)
{
    tftp_log("RRQ", "file=%s mode=%s", filename, mode);

    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        tftp_send_error(child_sock, client, ERR_NOTFOUND, "File not found");
        tftp_log("RRQ", "ERROR: %s not found", filename);
        return;
    }

    int netascii = (strcasecmp(mode, MODE_NETASCII) == 0);
    uint16_t block = 1;
    uint8_t  databuf[TFTP_DATA_SIZE];
    int      retries;
    ssize_t  nread;

    for (;;) {
        nread = (ssize_t)fread(databuf, 1, TFTP_DATA_SIZE, fp);
        if (nread < 0) {
            tftp_send_error(child_sock, client, ERR_UNDEF, "Read error");
            break;
        }

        /* netascii: convert LF → CRLF inline */
        if (netascii) {
            uint8_t converted[TFTP_DATA_SIZE * 2];
            size_t clen = 0;
            for (ssize_t k = 0; k < nread; k++) {
                if (databuf[k] == '\n' && clen < sizeof(converted) - 1) {
                    converted[clen++] = '\r';
                    converted[clen++] = '\n';
                } else if (clen < sizeof(converted)) {
                    converted[clen++] = databuf[k];
                }
            }
            /* clip to DATA_SIZE if conversion expanded */
            if (clen > TFTP_DATA_SIZE) {
                /* seek back the overflow bytes */
                long overflow = (long)(clen - TFTP_DATA_SIZE);
                fseek(fp, -overflow, SEEK_CUR);
                clen = TFTP_DATA_SIZE;
            }
            memcpy(databuf, converted, clen);
            nread = (ssize_t)clen;
        }

        /* Build DATA packet */
        tftp_data_t pkt;
        pkt.opcode = htons(OP_DATA);
        pkt.block  = htons(block);
        memcpy(pkt.data, databuf, (size_t)nread);
        size_t pkt_len = 4 + (size_t)nread;

        retries = 0;
        int acked = 0;

        while (retries < TFTP_MAX_RETRY && !acked) {
            sendto(child_sock, &pkt, pkt_len, 0,
                   (struct sockaddr *)client, sizeof(*client));
            tftp_log("RRQ", "Sent DATA block=%u size=%zd", block, nread);

            /* Wait for ACK */
            tftp_packet_t resp;
            struct sockaddr_in from;
            socklen_t fromlen = sizeof(from);
            ssize_t rlen = tftp_recv_packet(child_sock, &resp, &from, &fromlen,
                                            TFTP_TIMEOUT_SEC);
            if (rlen < 0) {
                tftp_log("RRQ", "Timeout block=%u retry=%d", block, retries + 1);
                retries++;
                continue;
            }
            if (ntohs(resp.opcode) == OP_ACK &&
                ntohs(resp.ack.block) == block) {
                tftp_log("RRQ", "ACK block=%u", block);
                acked = 1;
            }
        }

        if (!acked) {
            tftp_log("RRQ", "Transfer failed after %d retries", TFTP_MAX_RETRY);
            break;
        }

        /* End-of-file: last DATA block < 512 bytes signals completion */
        if (nread < TFTP_DATA_SIZE) {
            tftp_log("RRQ", "Transfer complete for %s", filename);
            break;
        }
        block++;
    }

    fclose(fp);
}

/* ── Handle a Write Request (WRQ) in child process ──────────────────────── */
static void handle_wrq(int child_sock, struct sockaddr_in *client,
                       const char *filename, const char *mode)
{
    tftp_log("WRQ", "file=%s mode=%s", filename, mode);

    /* Send initial ACK(0) */
    tftp_ack_t ack0;
    ack0.opcode = htons(OP_ACK);
    ack0.block  = htons(0);
    sendto(child_sock, &ack0, sizeof(ack0), 0,
           (struct sockaddr *)client, sizeof(*client));

    FILE *fp = fopen(filename, "wb");
    if (!fp) {
        tftp_send_error(child_sock, client, ERR_ACCESS, "Cannot create file");
        return;
    }

    int netascii = (strcasecmp(mode, MODE_NETASCII) == 0);
    uint16_t expected_block = 1;
    int done = 0;

    while (!done) {
        tftp_packet_t pkt;
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        ssize_t rlen = tftp_recv_packet(child_sock, &pkt, &from, &fromlen,
                                        TFTP_TIMEOUT_SEC);
        if (rlen < 0) {
            tftp_log("WRQ", "Timeout waiting for DATA block=%u", expected_block);
            break;
        }
        if (ntohs(pkt.opcode) != OP_DATA) {
            tftp_log("WRQ", "Unexpected opcode %u", ntohs(pkt.opcode));
            break;
        }
        uint16_t recv_block = ntohs(pkt.data.block);
        ssize_t  data_len   = rlen - 4;

        if (recv_block == expected_block) {
            uint8_t writebuf[TFTP_DATA_SIZE];
            size_t  writelen = (size_t)data_len;
            memcpy(writebuf, pkt.data.data, writelen);

            if (netascii)
                writelen = netascii_to_octet(writebuf, writelen);

            fwrite(writebuf, 1, writelen, fp);

            /* Send ACK for this block */
            tftp_ack_t ack;
            ack.opcode = htons(OP_ACK);
            ack.block  = htons(recv_block);
            sendto(child_sock, &ack, sizeof(ack), 0,
                   (struct sockaddr *)client, sizeof(*client));
            tftp_log("WRQ", "ACKed block=%u data_len=%zd",
                     recv_block, data_len);

            if (data_len < TFTP_DATA_SIZE) {
                done = 1;
                tftp_log("WRQ", "Transfer complete for %s", filename);
            }
            expected_block++;
        }
        /* duplicate block: re-ACK silently */
        else if (recv_block < expected_block) {
            tftp_ack_t ack;
            ack.opcode = htons(OP_ACK);
            ack.block  = htons(recv_block);
            sendto(child_sock, &ack, sizeof(ack), 0,
                   (struct sockaddr *)client, sizeof(*client));
        }
    }
    fclose(fp);
}

/* ── Child process entry point ───────────────────────────────────────────── */
static void run_transfer(struct sockaddr_in client_addr,
                         tftp_packet_t *req_pkt, ssize_t req_len __attribute__((unused)))
{
    /* Allocate a unique TID */
    uint16_t my_tid = (*g_tid_counter)++;
    if (*g_tid_counter >= 65534)
        *g_tid_counter = TFTP_TID_BASE;

    /* Open a new socket bound to the TID port */
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        perror("child socket");
        exit(EXIT_FAILURE);
    }

    struct sockaddr_in srv_addr;
    memset(&srv_addr, 0, sizeof(srv_addr));
    srv_addr.sin_family      = AF_INET;
    srv_addr.sin_addr.s_addr = INADDR_ANY;
    srv_addr.sin_port        = htons(my_tid);

    if (bind(sock, (struct sockaddr *)&srv_addr, sizeof(srv_addr)) < 0) {
        perror("child bind");
        close(sock);
        exit(EXIT_FAILURE);
    }

    tftp_log("CHILD", "TID=%u handling transfer", my_tid);

    /* Parse RRQ/WRQ packet */
    uint16_t opcode = ntohs(req_pkt->opcode);
    char *ptr = req_pkt->rwrq.filename_and_mode;
    char filename[256] = {0};
    char mode[32]      = {0};

    strncpy(filename, ptr, sizeof(filename) - 1);
    ptr += strlen(filename) + 1;
    strncpy(mode, ptr, sizeof(mode) - 1);

    if (opcode == OP_RRQ)
        handle_rrq(sock, &client_addr, filename, mode);
    else
        handle_wrq(sock, &client_addr, filename, mode);

    close(sock);
    exit(EXIT_SUCCESS);
}

/* ── Main server loop ────────────────────────────────────────────────────── */
int main(void)
{
    /* Shared memory for TID counter */
    g_tid_counter = mmap(NULL, sizeof(uint16_t),
                         PROT_READ | PROT_WRITE,
                         MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (g_tid_counter == MAP_FAILED) {
        perror("mmap");
        return EXIT_FAILURE;
    }
    *g_tid_counter = TFTP_TID_BASE;

    /* Reap zombies automatically */
    struct sigaction sa;
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    int server_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (server_sock < 0) { perror("socket"); return EXIT_FAILURE; }

    int optval = 1;
    setsockopt(server_sock, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family      = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port        = htons(TFTP_PORT);

    if (bind(server_sock, (struct sockaddr *)&server_addr,
             sizeof(server_addr)) < 0) {
        perror("bind port 69");
        close(server_sock);
        return EXIT_FAILURE;
    }

    tftp_log("SERVER", "TFTP server listening on port %d", TFTP_PORT);

    for (;;) {
        tftp_packet_t pkt;
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        ssize_t rlen = recvfrom(server_sock, pkt.raw, sizeof(pkt.raw), 0,
                                (struct sockaddr *)&client_addr, &client_len);
        if (rlen < 0) {
            if (errno == EINTR) continue;
            perror("recvfrom");
            continue;
        }

        uint16_t op = ntohs(pkt.opcode);
        if (op != OP_RRQ && op != OP_WRQ) {
            tftp_send_error(server_sock, &client_addr,
                            ERR_ILLEGALOP, "Illegal TFTP operation");
            continue;
        }

        tftp_log("SERVER", "Request opcode=%u from %s",
                 op, inet_ntoa(client_addr.sin_addr));

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            tftp_send_error(server_sock, &client_addr,
                            ERR_UNDEF, "Server resource exhausted");
            continue;
        }
        if (pid == 0) {
            /* Child */
            close(server_sock);
            run_transfer(client_addr, &pkt, rlen);
            /* run_transfer calls exit() */
        }
        /* Parent loops back to accept next request */
    }

    close(server_sock);
    munmap(g_tid_counter, sizeof(uint16_t));
    return EXIT_SUCCESS;
}
