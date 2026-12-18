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
// Later packets ACKed before the oldest missing one is resent early.
#define FAST_RETX_THRESHOLD 3

typedef struct {
    uint8_t buf[PKT_HDR_LEN + MAX_PAYLOAD];
    size_t len;
    int acked;
    int resent;
    uint64_t sent_ms;
    uint64_t deadline;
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
    int fast_retx = 0;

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
        } else if (strcmp(argv[i], "--fast_retx") == 0) {
            fast_retx = 1;
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (listen_port <= 0 || !peer_ip || peer_port <= 0 || !in_path || win <= 0 || rto_ms <= 0) {
        usage(argv[0]);
        return 1;
    }
    if (win > SR_MAX_WINDOW) {
        fprintf(stderr, "window too large (max %d)\n", SR_MAX_WINDOW);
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
        fclose(in);
        close(sock);
        return 1;
    }

    uint8_t recvbuf[PKT_HDR_LEN + MAX_PAYLOAD];
    uint8_t chunk[MAX_PAYLOAD];
    uint32_t base = 0;
    uint32_t next_seq = 0;
    int eof = 0;
    double srtt = 0.0;
    double rttvar = 0.0;
    int have_rtt = 0;
    uint64_t cur_rto = (uint64_t)rto_ms;
    int later_acks = 0;
    int base_fast_sent = 0;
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
            s->acked = 0;
            s->resent = 0;
            s->sent_ms = now_ms();
            s->deadline = s->sent_ms + cur_rto;
            printf("sent pkt %u %zu bytes window %u-%u\n", next_seq, nread, base, next_seq);
            next_seq++;
        }
        if (base == next_seq) {
            continue;
        }

        uint64_t earliest = UINT64_MAX;
        for (uint32_t q = base; q != next_seq; q++) {
            slot_t *s = &window[q % (uint32_t)win];
            if (!s->acked && s->deadline < earliest) {
                earliest = s->deadline;
            }
        }
        
        uint64_t now = now_ms();
        int wait;
        if (earliest > now) {
            wait = (int)(earliest - now);
        } else {
            wait = 0;
        }

        ssize_t n = netif_recv(sock, recvbuf, sizeof(recvbuf), wait);
        if (n > 0) {
            pkt_hdr_t hdr;
            if (pkt_parse(recvbuf, (size_t)n, &hdr, NULL, NULL) == 0 &&
                hdr.type == PKT_TYPE_ACK) {
                ack_rcvd++;
                uint32_t a = hdr.ack;
                slot_t *s = &window[a % (uint32_t)win];
                if (a - base < next_seq - base && !s->acked) {
                    s->acked = 1;
                    printf("got ack %u\n", a);
                    // Only time packets sent once: an ACK for a resent packet
                    // could belong to either copy (Karn's algorithm).
                    if (!s->resent) {
                        double r = (double)(now_ms() - s->sent_ms);
                        if (!have_rtt) {
                            srtt = r;
                            rttvar = r / 2.0;
                            have_rtt = 1;
                        } else {
                            double diff = srtt > r ? srtt - r : r - srtt;
                            rttvar = 0.75 * rttvar + 0.25 * diff;
                            srtt = 0.875 * srtt + 0.125 * r;
                        }
                        uint64_t est = (uint64_t)(srtt + 4.0 * rttvar);
                        cur_rto = est > (uint64_t)rto_ms ? est : (uint64_t)rto_ms;
                    }
                    if (a == base) {
                        uint32_t old_base = base;
                        while (base != next_seq && window[base % (uint32_t)win].acked) {
                            base++;
                        }
                        later_acks = 0;
                        base_fast_sent = 0;
                        printf("base moves %u -> %u\n", old_base, base);
                    } else if (fast_retx) {
                        later_acks++;
                        if (later_acks >= FAST_RETX_THRESHOLD && !base_fast_sent) {
                            slot_t *b = &window[base % (uint32_t)win];
                            netif_send(sock, b->buf, b->len);
                            data_sent++;
                            data_retx++;
                            b->resent = 1;
                            b->deadline = now_ms() + cur_rto;
                            base_fast_sent = 1;
                            printf("fast retransmit pkt %u (%d later acks)\n", base, later_acks);
                        }
                    }
                } else {
                    printf("got duplicate ack %u, ignoring\n", a);
                }
            } else {
                printf("dropped a bad packet\n");
            }
        }

        now = now_ms();
        for (uint32_t q = base; q != next_seq; q++) {
            slot_t *s = &window[q % (uint32_t)win];
            if (!s->acked && now >= s->deadline) {
                if (ack_rcvd == 0 && q == base) {
                    netif_connect(sock, peer_ip, peer_port);
                }
                netif_send(sock, s->buf, s->len);
                data_sent++;
                data_retx++;
                s->resent = 1;
                s->deadline = now + cur_rto;
                printf("timeout, resending pkt %u\n", q);
            }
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
