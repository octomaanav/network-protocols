# Network Protocols

Implementations of two layers of the network stack, tested under loss, delay and failing links:

- **[Reliable transport](reliable-transport/)** (C): Go-Back-N and Selective Repeat over UDP, with adaptive timeouts and fast retransmit.
- **[Routing protocols](routing-protocols/)** (Python): distance vector, distance vector with poisoned reverse, and link state, running in a discrete-event simulator.

## Results

**Selective Repeat moves data 2.7 times faster than Go-Back-N at 10% packet loss** (237 vs 88 kbps, with fast retransmit) and resends 21% of its packets instead of 74%.

![Goodput and retransmissions as packet loss increases](reliable-transport/benchmarks/plots/loss.png)

**Poisoned reverse cuts routing messages by 64% when a router fails** (141 vs 392 in the node deletion scenario), because neighbors stop offering each other routes that no longer exist. Link state needs 96.

![Shortest-path tree shown in the routing visualizer](docs/images/routing-visualizer.png)

## Quick start

Needs a C compiler, `make` and Python 3.8 or newer.

```bash
python3 -m pip install -r requirements.txt

# Send a file over a link with 5% loss and 5% reordering, and check it arrives intact
cd reliable-transport
./scripts/smoke_test.sh sr

# Watch routers find new paths as links change (opens a browser)
cd ../routing-protocols
python3 sim.py DV_SH events/demo.event --viz
```

Each folder has its own README covering the design, usage and measurements.

## About the project

I built this to see how network protocols behave when the network misbehaves. A protocol that looks fine on a clean link can waste most of its bandwidth once packets go missing, or send traffic in circles after a router fails. Running several protocols through the same failures makes those differences measurable.

The work is in the protocols themselves:

- **Transport:** the Go-Back-N and Selective Repeat senders and receivers.
- **Routing:** the distance vector, poisoned reverse and link state nodes.

Written by Manav Sharma.

## Acknowledgments

The protocols run on existing test infrastructure that I adapted but did not write from scratch:

- The routing simulator, visualizer and scenarios, based on [Routesim2](https://github.com/howdym/routesim2).
- The packet format, UDP wrapper and lossy-link emulator used by the transport protocols.
