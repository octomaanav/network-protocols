#include "netif.h"
#include "protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

#define FIN_MAX_TRIES 10

typedef struct {
    uint8_t buf[PKT_HDR_LEN + MAX_PAYLOAD];
    size_t len;
} slot_t;

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s --listen PORT --peer_ip IP --peer_port PORT --in FILE --win N --timeout MS\n",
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
    const char *in_path = NULL;
    int win = -1;
    int rto_ms = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--listen") == 0 && i + 1 < argc) {
            listen_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--peer_ip") == 0 && i + 1 < argc) {
            peer_ip = argv[++i];
        } else if (strcmp(argv[i], "--peer_port") == 0 && i + 1 < argc) {
            peer_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) {
            in_path = argv[++i];
        } else if (strcmp(argv[i], "--win") == 0 && i + 1 < argc) {
            win = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            rto_ms = atoi(argv[++i]);
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (listen_port <= 0 || !peer_ip || peer_port <= 0 || !in_path || win <= 0 || rto_ms <= 0) {
        usage(argv[0]);
        return 1;
    }

    FILE *in = fopen(in_path, "rb");
    if (!in) {
        perror("fopen");
        return 1;
    }

    struct stat st;
    if (fstat(fileno(in), &st) != 0) {
        perror("fstat");
        fclose(in);
        return 1;
    }
    uint64_t file_size = (uint64_t)st.st_size;

    // Create a UDP socket through the netif wrapper (emulator-aware).
    int sock = netif_socket();
    if (sock < 0) {
        fclose(in);
        return 1;
    }

    // Bind local port for this sender.
    if (netif_bind(sock, listen_port) != 0) {
        fclose(in);
        close(sock);
        return 1;
    }
    // Tell emulator which peer port to forward to.
    if (netif_connect(sock, peer_ip, peer_port) != 0) {
        fclose(in);
        close(sock);
        return 1;
    }

    slot_t *window = calloc((size_t)win, sizeof(slot_t));
    if (!window) {
        perror("calloc");
        fclose(in);
        close(sock);
        return 1;
    }

    uint8_t recvbuf[PKT_HDR_LEN + MAX_PAYLOAD];
    uint8_t chunk[MAX_PAYLOAD];
    uint32_t base = 0;
    uint32_t next_seq = 0;
    int eof = 0;
    int timer_on = 0;
    uint64_t timer_deadline = 0;
    uint64_t data_sent = 0;
    uint64_t data_retx = 0;
    uint64_t ack_rcvd = 0;
    uint64_t start_ms = now_ms();
    uint64_t end_ms = 0;

    while (!eof || base != next_seq) {
        while (!eof && next_seq - base < (uint32_t)win) {
            size_t nread = fread(chunk, 1, MAX_PAYLOAD, in);
            if (nread == 0) {
                eof = 1;
                printf("reached end of file, %u packets total\n", next_seq);
                break;
            }
            slot_t *s = &window[next_seq % (uint32_t)win];
            s->len = pkt_build_data(s->buf, sizeof(s->buf), next_seq, chunk, (uint16_t)nread);
            if (s->len == 0) {
                fprintf(stderr, "packet build failed\n");
                free(window);
                fclose(in);
                close(sock);
                return 1;
            }
            netif_send(sock, s->buf, s->len);
            data_sent++;
            printf("sent pkt %u (%zu bytes), window %u-%u\n", next_seq, nread, base, next_seq);
            if (base == next_seq) {
                timer_on = 1;
                timer_deadline = now_ms() + (uint64_t)rto_ms;
                printf("timer started for pkt %u\n", base);
            }
            next_seq++;
        }
        if (base == next_seq) {
            continue;
        }

        uint64_t now = now_ms();
        int wait;
        if (timer_deadline > now) {
            wait = (int)(timer_deadline - now);
        } else {
            wait = 0;
        }
        
        ssize_t n = netif_recv(sock, recvbuf, sizeof(recvbuf), wait);
        if (n > 0) {
            pkt_hdr_t hdr;
            if (pkt_parse(recvbuf, (size_t)n, &hdr, NULL, NULL) == 0 &&
                hdr.type == PKT_TYPE_ACK) {
                ack_rcvd++;
                if (hdr.ack > base && hdr.ack <= next_seq) {
                    printf("got ack %u, base moves %u -> %u\n", hdr.ack, base, hdr.ack);
                    base = hdr.ack;
                    if (base == next_seq) {
                        timer_on = 0;
                        printf("all sent pkts acked, timer stopped\n");
                    } else {
                        timer_deadline = now_ms() + (uint64_t)rto_ms;
                        printf("timer restarted for pkt %u\n", base);
                    }
                } else {
                    printf("got duplicate ack %u, ignoring (base %u)\n", hdr.ack, base);
                }
            } else {
                printf("dropped a bad packet\n");
            }
        }

        if (timer_on && now_ms() >= timer_deadline) {
            printf("timeout, resending pkts %u-%u\n", base, next_seq - 1);
            if (ack_rcvd == 0) {
                netif_connect(sock, peer_ip, peer_port);
            }
            for (uint32_t s = base; s != next_seq; s++) {
                slot_t *sl = &window[s % (uint32_t)win];
                netif_send(sock, sl->buf, sl->len);
                data_sent++;
                data_retx++;
            }
            timer_deadline = now_ms() + (uint64_t)rto_ms;
        }
    }

    printf("all data acked, sending FIN\n");
    uint8_t finbuf[PKT_HDR_LEN];
    size_t fin_len = pkt_build_fin(finbuf, sizeof(finbuf), next_seq);
    for (int tries = 0; tries < FIN_MAX_TRIES && !end_ms; tries++) {
        if (tries > 0 && ack_rcvd == 0) {
            netif_connect(sock, peer_ip, peer_port);
        }
        netif_send(sock, finbuf, fin_len);
        printf("sent FIN (try %d)\n", tries + 1);
        uint64_t deadline = now_ms() + (uint64_t)rto_ms;
        while (!end_ms) {
            uint64_t now = now_ms();
            if (now >= deadline) {
                break;
            }
            ssize_t n = netif_recv(sock, recvbuf, sizeof(recvbuf), (int)(deadline - now));
            if (n <= 0) {
                continue;
            }
            pkt_hdr_t hdr;
            if (pkt_parse(recvbuf, (size_t)n, &hdr, NULL, NULL) != 0) {
                continue;
            }
            if (hdr.type == PKT_TYPE_FINACK) {
                end_ms = now_ms();
                printf("got FINACK, done\n");
            } else if (hdr.type == PKT_TYPE_ACK) {
                ack_rcvd++;
                printf("got late ack %u during FIN\n", hdr.ack);
            }
        }
    }
    if (!end_ms) {
        fprintf(stderr, "no FINACK after %d tries\n", FIN_MAX_TRIES);
        end_ms = now_ms();
    }

    double elapsed_ms = (end_ms > start_ms) ? (double)(end_ms - start_ms) : 1.0;
    double goodput_kbps = (file_size * 8.0) / (elapsed_ms);

    printf("FILE_BYTES=%llu\n", (unsigned long long)file_size);
    printf("CHUNK_BYTES=%d\n", MAX_PAYLOAD);
    printf("WIN=%d\n", win);
    printf("DATA_SENT_PKTS=%llu\n", (unsigned long long)data_sent);
    printf("DATA_RETX_PKTS=%llu\n", (unsigned long long)data_retx);
    printf("ACK_RCVD_PKTS=%llu\n", (unsigned long long)ack_rcvd);
    printf("ELAPSED_MS=%.0f\n", elapsed_ms);
    printf("GOODPUT_KBPS=%.2f\n", goodput_kbps);

    free(window);
    fclose(in);
    close(sock);
    return 0;
}
