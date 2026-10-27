#include "netif.h"
#include "protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>

#define FIN_LINGER_MS 2000

typedef struct {
    uint8_t data[MAX_PAYLOAD];
    uint16_t len;
    uint32_t seq;
    int present;
} rslot_t;

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s --listen PORT --peer_ip IP --peer_port PORT --out FILE [--win N]\n",
            prog);
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

int main(int argc, char **argv) {
    int listen_port = -1;
    const char *peer_ip = NULL;
    int peer_port = -1;
    const char *out_path = NULL;
    int win = SR_MAX_WINDOW;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--listen") == 0 && i + 1 < argc) {
            listen_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--peer_ip") == 0 && i + 1 < argc) {
            peer_ip = argv[++i];
        } else if (strcmp(argv[i], "--peer_port") == 0 && i + 1 < argc) {
            peer_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--win") == 0 && i + 1 < argc) {
            win = atoi(argv[++i]);
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (listen_port <= 0 || !peer_ip || peer_port <= 0 || !out_path ||
        win <= 0 || win > SR_MAX_WINDOW) {
        usage(argv[0]);
        return 1;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        perror("fopen");
        return 1;
    }

    // Create a UDP socket through the netif wrapper (emulator-aware).
    int sock = netif_socket();
    if (sock < 0) {
        fclose(out);
        return 1;
    }

    // Bind local port for this receiver.
    if (netif_bind(sock, listen_port) != 0) {
        fclose(out);
        close(sock);
        return 1;
    }
    // Tell emulator which peer port to forward to.
    if (netif_connect(sock, peer_ip, peer_port) != 0) {
        fclose(out);
        close(sock);
        return 1;
    }

    rslot_t *buffer = calloc((size_t)win, sizeof(rslot_t));
    if (!buffer) {
        perror("calloc");
        fclose(out);
        close(sock);
        return 1;
    }

    uint8_t recvbuf[PKT_HDR_LEN + MAX_PAYLOAD];
    uint8_t ackbuf[PKT_HDR_LEN];

    uint32_t expected = 0;
    int done = 0;
    int fin_seen = 0;
    uint64_t fin_deadline_ms = 0;
    int got_pkt = 0;

    while (!done) {
        int timeout_ms = -1;
        if (!got_pkt) {
            timeout_ms = 200;
        }
        if (fin_seen) {
            uint64_t now = now_ms();
            if (now >= fin_deadline_ms) {
                printf("no more FINs, exiting\n");
                done = 1;
                break;
            }
            timeout_ms = (int)(fin_deadline_ms - now);
        }

        // Receive a packet with optional timeout.
        ssize_t n = netif_recv(sock, recvbuf, sizeof(recvbuf), timeout_ms);
        if (n < 0) {
            perror("recv");
            break;
        }
        if (n == 0) {
            if (!got_pkt) {
                netif_connect(sock, peer_ip, peer_port);
            }
            continue;
        }
        got_pkt = 1;

        pkt_hdr_t hdr;
        const uint8_t *payload = NULL;
        uint16_t payload_len = 0;
        // Parse header and validate CRC.
        if (pkt_parse(recvbuf, (size_t)n, &hdr, &payload, &payload_len) != 0) {
            printf("dropped a bad packet\n");
            continue;
        }
        if (hdr.type == PKT_TYPE_DATA) {
            uint32_t seq = hdr.seq;
            if (seq - expected < (uint32_t)win) {
                rslot_t *s = &buffer[seq % (uint32_t)win];
                if (!s->present) {
                    memcpy(s->data, payload, payload_len);
                    s->len = payload_len;
                    s->seq = seq;
                    s->present = 1;
                    if (seq == expected) {
                        printf("got pkt %u\n", seq);
                    } else {
                        printf("got pkt %u early (waiting for %u), buffering it\n", seq, expected);
                    }
                } else {
                    printf("got pkt %u again, already buffered\n", seq);
                }
            } else if (expected - seq <= (uint32_t)win) {
                printf("got pkt %u again, already written\n", seq);
            } else {
                printf("got pkt %u outside the window, dropping it\n", seq);
                continue;
            }

            size_t pktlen = pkt_build_ack(ackbuf, sizeof(ackbuf), seq);
            if (pktlen > 0) {
                netif_send(sock, ackbuf, pktlen);
            }
            printf("sent ack %u\n", seq);

            while (buffer[expected % (uint32_t)win].present &&
                   buffer[expected % (uint32_t)win].seq == expected) {
                rslot_t *s = &buffer[expected % (uint32_t)win];
                if (s->len > 0) {
                    fwrite(s->data, 1, s->len, out);
                }
                s->present = 0;
                printf("wrote pkt %u to file\n", expected);
                expected++;
            }
        } else if (hdr.type == PKT_TYPE_FIN) {
            // FIN marks end of file; reply with FINACK.
            size_t pktlen = pkt_build_finack(ackbuf, sizeof(ackbuf), expected);
            if (pktlen > 0) {
                netif_send(sock, ackbuf, pktlen);
            }
            printf("got FIN, sent FINACK\n");
            fin_seen = 1;
            fin_deadline_ms = now_ms() + FIN_LINGER_MS;
        }
    }

    free(buffer);
    fclose(out);
    close(sock);
    return done ? 0 : 1;
}
