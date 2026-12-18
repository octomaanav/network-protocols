import heapq
import json

from simulator.node import Node


class LinkStateNode(Node):
    """Link state routing: flooding plus Dijkstra.

    Each node floods a link state packet (LSP) listing its own links. Every
    node collects the LSPs into a database, which is a map of the network, and
    computes shortest paths on it locally.
    """

    def __init__(self, id):
        super().__init__(id)
        self.database = {}  # node -> {"version": [time, seq], "links": {neighbor: cost}}
        self.database[id] = {"version": [0, 0], "links": {}}
        self.seq = 0
        self.routes = None  # dest -> [cost, next_hop], or None when out of date

    def __str__(self):
        self.compute_routes()
        text = "Node: " + str(self.id) + "\n"
        for dest in sorted(self.routes):
            cost, next_hop = self.routes[dest]
            text += "  to %s: cost %s, next hop %s\n" % (dest, cost, next_hop)
        return text

    def link_has_been_updated(self, neighbor, latency):
        """A direct link was added or changed, or deleted if latency is -1."""
        self.logging.debug("t=%d link to %d is now %d", self.get_time(), neighbor, latency)
        links = self.database[self.id]["links"]
        new_neighbor = latency != -1 and neighbor not in links

        if latency == -1:
            links.pop(neighbor, None)
        else:
            links[neighbor] = latency

        # The simulation time comes first in the version, so a node that is
        # deleted and added again later outranks its own old packets.
        self.seq += 1
        self.database[self.id]["version"] = [self.get_time(), self.seq]
        self.routes = None

        for other in links:
            if other == neighbor and new_neighbor:
                # The new link may join two separate parts of the network, so
                # share everything we know and not just our own links.
                self.send_packets(other, list(self.database))
            else:
                self.send_packets(other, [self.id])

    def process_incoming_routing_message(self, m):
        msg = json.loads(m)
        sender = msg["from"]
        fresh = []
        reclaimed = False

        for packet in msg["packets"]:
            origin = packet["origin"]
            # JSON turns integer keys into strings, so convert them back.
            links = {}
            for neighbor in packet["links"]:
                links[int(neighbor)] = packet["links"][neighbor]

            if origin == self.id:
                # A packet of our own that we did not send means we were deleted
                # and added again. Outrank it, or everyone keeps the old one.
                own = self.database[self.id]
                same = packet["version"] == own["version"] and links == own["links"]
                if packet["version"] >= own["version"] and not same:
                    self.seq = packet["version"][1] + 1
                    self.database[self.id]["version"] = [self.get_time(), self.seq]
                    reclaimed = True
                continue
            known = self.database.get(origin)
            if known is not None and packet["version"] <= known["version"]:
                continue
            self.database[origin] = {"version": packet["version"], "links": links}
            fresh.append(origin)

        if fresh:
            self.routes = None

        # Only pass on what was new to us, which is what ends the flood.
        for neighbor in self.database[self.id]["links"]:
            origins = []
            if neighbor != sender:
                origins = list(fresh)
            if reclaimed:
                origins.append(self.id)
            if origins:
                self.send_packets(neighbor, origins)

    def get_next_hop(self, destination):
        self.compute_routes()
        if destination in self.routes:
            return self.routes[destination][1]
        return -1

    def send_packets(self, neighbor, origins):
        packets = []
        for origin in origins:
            entry = self.database[origin]
            packets.append({"origin": origin, "version": entry["version"], "links": entry["links"]})
        self.send_to_neighbor(neighbor, json.dumps({"from": self.id, "packets": packets}))

    def compute_routes(self):
        """Dijkstra from this node. Runs only when a route is needed after a change."""
        if self.routes is not None:
            return

        self.routes = {}
        queue = [(0, self.id, self.id)]  # (cost, node, first hop on the way there)
        while queue:
            cost, node, first_hop = heapq.heappop(queue)
            if node in self.routes:
                continue
            self.routes[node] = [cost, first_hop]

            # Packets of deleted or cut-off nodes can linger in the database.
            # They do no harm: no reachable node lists a link to them anymore.
            # A node whose own packet has not arrived yet has no links to follow.
            if node not in self.database:
                continue
            links = self.database[node]["links"]
            for neighbor in links:
                hop = neighbor if node == self.id else first_hop
                heapq.heappush(queue, (cost + links[neighbor], neighbor, hop))
