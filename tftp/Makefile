# Developer : sai
# Project   : RFC 1350 TFTP Server & Client
# Date      : 2025-10-13

CC      = gcc
CFLAGS  = -Wall -Wextra -std=c99 -g -D_POSIX_C_SOURCE=200809L
TARGETS = tftp_server tftp_client

.PHONY: all clean

all: $(TARGETS)

tftp_server: tftp_server.c tftp_common.h
	$(CC) $(CFLAGS) -o $@ tftp_server.c

tftp_client: tftp_client.c tftp_common.h
	$(CC) $(CFLAGS) -o $@ tftp_client.c

clean:
	rm -f $(TARGETS) *.o
