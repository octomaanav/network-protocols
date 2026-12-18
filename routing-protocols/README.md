# Routing Protocols

Three routing protocols running in a discrete-event network simulator. Each router knows only its own links and what its neighbors tell it. The simulator changes the network while they run, then compares their routes with the true shortest paths.

## Protocols

**Distance vector (`DV`).** Each router tells its neighbors how far it is from every destination. A router rebuilds its table whenever a link changes or a neighbor's vector arrives, and sends an update only if the result changed.

**Distance vector with poisoned reverse (`DV_SH`).** The same, except that a route is advertised as unreachable to the neighbor it goes through. Two routers can then no longer convince each other that a dead route still works.

**Link state (`LS`).** Each router floods a list of its own links. Everyone builds a map of the whole network and runs Dijkstra on it.

### Design decisions

- **Loops are caught by hop count, not by a cost limit.** The usual fix for count-to-infinity is to treat any cost above a limit as unreachable. That breaks on valid but expensive routes, and `case_4` has links of cost 10,000,000. Vectors here carry a hop count instead, and a route with as many hops as there are known routers must be a loop.
- **Messages are versioned.** When a link gets faster, a new message can overtake an older one. Each message carries a time and sequence number so late arrivals are ignored.
- **Link state computes routes on demand.** Dijkstra runs when a route is needed, not after every packet, so a burst of changes costs one computation.

## Run it

Install the packages in `../requirements.txt` first.

```bash
python3 sim.py DV_SH events/demo.event            # run one scenario
python3 sim.py DV_SH events/demo.event --viz      # replay it in a browser
python3 sim.py DV_SH events/demo.event --debug    # log every table update

# Run every scenario
python3 run_tests.py LS events events/scenarios events/adversarial --timeout 120
```

## Results

All three protocols pass all 108 route checks across 18 scenarios. Messages sent in the most telling ones:

| Scenario | DV | DV_SH | LS |
|---|---:|---:|---:|
| `case_6`: a router fails | 392 | 141 | 96 |
| `case_4`: the only cheap link between two triangles fails | 224 | 146 | 176 |
| `delete_and_rebuild`: links removed and restored | 30,139 | 18,833 | 10,967 |
| `island_link`: part of the network is cut off | 8,214 | 25,766 | 915 |
| `case_8`: 100 routers, 300 links, 113 cost changes | 96,605 | 90,341 | 197,469 |

- **Poisoned reverse is not always cheaper.** It only stops loops between two routers. When part of the network is cut off, longer loops still form, and it also has to send an update whenever a next hop changes.
- **Link state wins when things break** and loses when many costs change, because every change is flooded to everyone.

**Known limitation:** if a router is removed and added back within a single time step, its old and new messages carry the same time and can be confused, which can leave wrong routes behind.

## Scenario files

A scenario is a list of timed events:

```
0   ADD_LINK 0 1 5       # routers 0 and 1, cost 5 (routers are created as needed)
0   ADD_LINK 1 2 3
100 CHANGE_LINK 0 1 8
200 DELETE_LINK 1 2
300 DELETE_NODE 2
400 DRAW_PATH 0 1        # check one route
400 DRAW_TREE 0          # check all routes from router 0
```

A link's cost is also its delay: a message over a cost-5 link arrives five time units later. `DUMP_NODE id` prints a router's table. In real files, put comments on their own line and separate fields with single spaces.

## Layout

```
protocols/      the routing protocols
simulator/      event queue, network model, route checking
visualizer/     browser replay
events/         scenarios
sim.py          run one scenario
run_tests.py    run many and summarize
```

To add a protocol, subclass `simulator.node.Node`, implement `link_has_been_updated`, `process_incoming_routing_message` and `get_next_hop`, and register it in `simulator/config.py`.
