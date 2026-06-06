# RFC 1350 TFTP — Multi-Process Server & Interactive Client

**Developer:** sai  
**Date:** 2025-10-13  
**Standard:** RFC 1350 (Trivial File Transfer Protocol Revision 2)

---

## Architecture Overview

```
                 UDP:69
Client ──────────────────► Main Server (port 69)
                                │
                         fork() on RRQ/WRQ
                                │
                    ┌───────────▼───────────┐
                    │  Child Process        │
                    │  TID port 20000+      │
                    │  Lock-step ACK loop   │
                    │  Timeout & Retry ×5   │
                    └───────────────────────┘
```

The server parent binds permanently to UDP port **69** and never performs I/O itself — it forks a child on every valid request. Each child selects a unique Transfer ID (TID) starting from port **20000**, incremented through shared memory, establishing a private UDP socket for that transfer.

---

## File Structure

```
tftp/
├── tftp_common.h    Packet structures, opcodes, error codes, shared declarations
├── tftp_server.c    Multi-process server — fork per request, TID management
├── tftp_client.c    Interactive client — shell prompt, get/put/mode commands
└── Makefile
```

---

## Build

```bash
make
```

Produces `tftp_server` and `tftp_client` binaries.

---

## Running

### Server (requires root or CAP_NET_BIND_SERVICE for port 69)

```bash
sudo ./tftp_server &
```

Or run on a high port by editing `TFTP_PORT` in `tftp_common.h`.

### Client

```bash
./tftp_client
```

```
tftp> connect 127.0.0.1
Connected to 127.0.0.1
tftp> mode octet
Mode set to octet
tftp> put hello.txt
Sent 'hello.txt' successfully.
tftp> get hello.txt
Received 'hello.txt' successfully.
tftp> bye
Goodbye.
```

---

## Protocol Flow

### RRQ (Read)

```
Client                         Server (child TID=20000)
   │──── RRQ "file.txt" ──────►│
   │◄─── DATA block=1 ─────────│
   │──── ACK  block=1 ─────────►│
   │◄─── DATA block=2 ─────────│
   │──── ACK  block=2 ─────────►│
   │◄─── DATA block=N (<512B)──│   ← EOF signal
   │──── ACK  block=N ─────────►│
```

### WRQ (Write)

```
Client                         Server (child TID=20000)
   │──── WRQ "file.txt" ──────►│
   │◄─── ACK block=0 ──────────│
   │──── DATA block=1 ─────────►│
   │◄─── ACK block=1 ──────────│
   ...
   │──── DATA block=N (<512B)──►│   ← EOF signal
   │◄─── ACK block=N ──────────│
```

---

## Timeout & Retransmission

- Timeout per packet: **5 seconds**
- Maximum retries: **5**
- On ACK loss: sender retransmits the last DATA block
- On DATA loss: receiver does not ACK; sender times out and retransmits

---

## Transfer Modes

| Mode       | Description                          |
|------------|--------------------------------------|
| `octet`    | Binary — exact byte-for-byte copy    |
| `netascii` | Text — CRLF normalisation on transfer|

---

## Error Codes

| Code | Meaning              |
|------|----------------------|
| 0    | Not defined          |
| 1    | File not found       |
| 2    | Access violation     |
| 3    | Disk full            |
| 4    | Illegal TFTP op      |
| 5    | Unknown TID          |
| 6    | File already exists  |
| 7    | No such user         |

---

## License

MIT — see LICENSE file.
