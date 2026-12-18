import json

from simulator.node import Node

# Cost advertised for a route the receiver must not use (see split_horizon.py).
POISONED = -1


class DistanceVectorNode(Node):
    """Distance vector routing (distributed Bellman-Ford).

    Each node keeps the last vector it heard from every neighbor. When a link
    changes or a vector arrives, it rebuilds its table from that state and
    tells its neighbors only if the table changed.

    Vectors carry a hop count next to each cost. A loop-free path visits a node
    at most once, so a route with as many hops as there are known nodes must be
    a loop and is dropped. This stops count-to-infinity without putting a limit
    on how expensive a valid route can be.
    """

    def __init__(self, id):
        super().__init__(id)
        self.link_cost = {}         # neighbor -> cost of the direct link
        self.neighbor_vectors = {}  # neighbor -> {dest: [cost, hops]}
        self.last_seen = {}         # neighbor -> [time, seq] of its newest vector
        self.known_nodes = {id}
        self.table = {id: [0, id, 0]}  # dest -> [cost, next_hop, hops]
        self.seq = 0

    def __str__(self):
        text = "Node: " + str(self.id) + "\n"
        for dest in sorted(self.table):
            cost, next_hop, hops = self.table[dest]
            text += "  to %s: cost %s, next hop %s\n" % (dest, cost, next_hop)
        return text

    def link_has_been_updated(self, neighbor, latency):
        """A direct link was added or changed, or deleted if latency is -1."""
        self.logging.debug("t=%d link to %d is now %d", self.get_time(), neighbor, latency)
        new_neighbor = False

        if latency == -1:
            self.link_cost.pop(neighbor, None)
            self.neighbor_vectors.pop(neighbor, None)
            self.last_seen.pop(neighbor, None)
        else:
            new_neighbor = neighbor not in self.link_cost
            self.link_cost[neighbor] = latency
            self.known_nodes.add(neighbor)

        if self.update_table():
            self.send_vector(self.link_cost)
        elif new_neighbor:
            # Nothing changed here, but this neighbor has never seen our table.
            self.send_vector([neighbor])

    def process_incoming_routing_message(self, m):
        msg = json.loads(m)
        sender = msg["from"]
        version = [msg["time"], msg["seq"]]

        # The link may have been deleted while the message was in flight.
        if sender not in self.link_cost:
            self.logging.debug("t=%d ignored vector from ex-neighbor %d", self.get_time(), sender)
            return

        # Messages can overtake each other when a link's latency drops.
        if sender in self.last_seen and version <= self.last_seen[sender]:
            self.logging.debug("t=%d ignored stale vector from %d", self.get_time(), sender)
            return
        self.last_seen[sender] = version

        # JSON turns integer keys into strings, so convert them back.
        vector = {}
        for dest in msg["vector"]:
            vector[int(dest)] = msg["vector"][dest]
            self.known_nodes.add(int(dest))
        self.neighbor_vectors[sender] = vector

        if self.update_table():
            self.send_vector(self.link_cost)

    def get_next_hop(self, destination):
        if destination in self.table:
            return self.table[destination][1]
        return -1

    def update_table(self):
        """Rebuild the table from scratch. Returns True if neighbors must be told."""
        max_hops = len(self.known_nodes)
        new_table = {self.id: [0, self.id, 0]}

        for neighbor in self.link_cost:
            # What this neighbor can reach. It is 0 away from itself, which
            # gives us the direct link.
            options = dict(self.neighbor_vectors.get(neighbor, {}))
            options[neighbor] = [0, 0]

            for dest in options:
                advertised, hops = options[dest]
                # The poison check must come before the cost is added up,
                # otherwise -1 would look like a very cheap route.
                if dest == self.id or advertised == POISONED:
                    continue
                cost = self.link_cost[neighbor] + advertised
                hops = hops + 1
                if hops >= max_hops:
                    continue

                best = new_table.get(dest)
                if best is None or cost < best[0] or (cost == best[0] and hops < best[2]):
                    new_table[dest] = [cost, neighbor, hops]

        changed = self.advertised_view(new_table) != self.advertised_view(self.table)
        self.table = new_table
        self.logging.debug("t=%d changed=%s table=%s", self.get_time(), changed, self.table)
        return changed

    def advertised_view(self, table):
        """The parts of a table that neighbors can notice: cost and hops."""
        view = {}
        for dest in table:
            cost, next_hop, hops = table[dest]
            view[dest] = [cost, hops]
        return view

    def build_vector(self, neighbor):
        """The vector to send to one neighbor. Plain DV tells everyone the same."""
        return self.advertised_view(self.table)

    def send_vector(self, neighbors):
        self.seq += 1
        for neighbor in neighbors:
            msg = {
                "from": self.id,
                "time": self.get_time(),
                "seq": self.seq,
                "vector": self.build_vector(neighbor),
            }
            self.send_to_neighbor(neighbor, json.dumps(msg))
