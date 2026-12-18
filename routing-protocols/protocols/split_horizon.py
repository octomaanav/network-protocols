from protocols.distance_vector import DistanceVectorNode, POISONED


class SplitHorizonNode(DistanceVectorNode):
    """Distance vector with split horizon and poisoned reverse.

    A route that goes through neighbor N is useless to N, so it is advertised
    to N as unreachable. Two neighbors can then never bounce a dead route back
    and forth. Loops of three or more nodes are still possible, so the hop
    limit from the base class stays in place.
    """

    def build_vector(self, neighbor):
        vector = {}
        for dest in self.table:
            cost, next_hop, hops = self.table[dest]
            if next_hop == neighbor and dest != self.id:
                cost = POISONED
            vector[dest] = [cost, hops]
        return vector

    def advertised_view(self, table):
        # The next hop decides which entries are poisoned, so a change of next
        # hop has to be announced even when the cost stays the same.
        return table
