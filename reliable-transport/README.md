# Reliable Transport

Reliable file transfer over UDP, implemented twice: Go-Back-N and Selective Repeat. Both deliver files intact when packets are lost, delayed or reordered.

## How it works

| | Go-Back-N | Selective Repeat |
|---|---|---|
| Acknowledgments | Cumulative: "everything before N arrived" | One per packet |
| Timers | One, for the oldest unacknowledged packet | One per packet |
| On timeout | Resends the whole window | Resends only the missing packet |
| Out-of-order packets | Dropped by the receiver | Buffered until the gap is filled |

Both use 1000-byte payloads, a CRC32 on every packet, and a FIN/FINACK exchange to finish. The receiver stays around for two seconds after a FIN in case its FINACK is lost.

Selective Repeat also has:

- **Adaptive timeouts.** It estimates round-trip time from acknowledgments and raises the timeout when the link is slower than expected. `--timeout` sets the minimum. Resent packets are not timed, since their acknowledgment could belong to either copy.
- **Fast retransmit** (`--fast_retx`). Once three later packets are acknowledged, the oldest missing one is resent without waiting for its timer.

## Run it

```bash
make
./scripts/smoke_test.sh gbn     # or: sr
```

To run the parts by hand, use three terminals:

```bash
./emulator.py --loss 0.05 --delay_ms 50 --reorder 0.05 --rate_kbps 1500
./receiver_sr --listen 10001 --peer_ip 127.0.0.1 --peer_port 10000 --out received.bin --win 20
./sender_sr   --listen 10000 --peer_ip 127.0.0.1 --peer_port 10001 --in file.bin --win 20 --timeout 200 --fast_retx
```

All traffic passes through the emulator, which drops, delays and reorders packets:

```
sender :10000  <-->  emulator :11000  <-->  receiver :10001
```

## Measurements

Each point is one 300 KB transfer over an emulated 1.5 Mbps link with a fixed random seed, so small differences between points are noise. All 63 transfers arrived intact.

![Effect of packet loss](benchmarks/plots/loss.png)

Every loss costs Go-Back-N a full window. At 10% loss, 74% of the packets it sends are repeats, against about 21% for Selective Repeat.

![Effect of window size](benchmarks/plots/window.png)

A larger window helps until the link is full. After that it hurts Go-Back-N, because each timeout resends more packets. At window 80 it reaches 571 kbps, while Selective Repeat reaches 1066.

![Effect of delay](benchmarks/plots/delay.png)

To reproduce these (takes a little over a minute):

```bash
python3 scripts/benchmark.py
python3 scripts/plot_results.py
```

## Layout

```
sender_gbn.c, receiver_gbn.c   Go-Back-N
sender_sr.c, receiver_sr.c     Selective Repeat
lib/, include/                 packet format, CRC32, UDP wrapper
emulator.py                    lossy link
scripts/                       smoke test, benchmarks, plots
benchmarks/                    recorded results and plots
```
