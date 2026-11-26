import json

from simulator.node import Node


class Distance_Vector_Node(Node):

    def __init__(self, id):
        super().__init__(id)

        # cost of my direct link to each neighbor
        self.cost_link = {}

        # neighbour distance graph
        self.neighbor_dv = {} # neighbor -> {dest: [cost, hops]}

        # time and seq of last m that i got from each neighbor
        self.last_time = {}
        self.last_seq = {}

        # visited nodes
        self.known_nodes = set()
        self.known_nodes.add(id)

        self.table = {} # dest -> [cost, next_hop, hops]
        self.table[id] = [0, id, 0]

        self.seq = 0

    def __str__(self):
        text = "Node: " + str(self.id) + "\n"
        sorted_dests = sorted(self.table)
        for dest in sorted_dests:
            cost = self.table[dest][0]
            next_hop = self.table[dest][1]
            text += "  to " + str(dest) + ": cost " + str(cost) + ", next hop " + str(next_hop) + "\n"
        return text

    def link_has_been_updated(self, neighbor, latency):
        print()
        print("t =", self.get_time(), "; node", self.id, "; link_has_been_updated(", neighbor, ",", latency, ")")
        new_neighbor = False

        if latency == -1:
            
            if neighbor in self.cost_link:
                del self.cost_link[neighbor]
            if neighbor in self.neighbor_dv:
                del self.neighbor_dv[neighbor]
            if neighbor in self.last_time:
                del self.last_time[neighbor]
                del self.last_seq[neighbor]
        else:
            # this link was updated so we have to update our storedtable
            if neighbor not in self.cost_link:
                new_neighbor = True
            self.cost_link[neighbor] = latency
            self.known_nodes.add(neighbor)

        print("cost_link:", self.cost_link)
        print("known_nodes:", self.known_nodes)
        print("table:", self.table)
        print("seq:", self.seq)

        changed = self.update_table()
        if changed:
            self.send_dv(self.cost_link)
        elif new_neighbor:
            # our table did not change but this new neighbor has never seen it
            print("table did not change. howevr", neighbor, "is a new neighbor")
            self.send_dv([neighbor])
        else:
            print("table did not change, not sending anything")

    def process_incoming_routing_message(self, m):
        print()
        print("t =", self.get_time(), "; node", self.id, "; process_incoming_routing_message(m)")
        print("m =", m)
        msg = json.loads(m)
        sender = msg["from"]
        msg_time = msg["time"]
        msg_seq = msg["seq"]

        #  link to the sender was deleted when the message was alreadyon the way
        if sender not in self.cost_link:
            print("ignored and no link to", sender, "any more")
            return

        if sender in self.last_time:
            if msg_time < self.last_time[sender]:
                print("ignored as its older than the last message from", sender)
                return
            if msg_time == self.last_time[sender] and msg_seq <= self.last_seq[sender]:
                print("ignored as its older than the last message from", sender)
                return
        self.last_time[sender] = msg_time
        self.last_seq[sender] = msg_seq

        # json lib to turn the keys into strings and thats why we need to change them back to ints
        dv = {}
        for dest in msg["dv"]:
            dv[int(dest)] = msg["dv"][dest]
            self.known_nodes.add(int(dest))
        self.neighbor_dv[sender] = dv
        print("saved", sender, "vector:", dv)

        changed = self.update_table()
        if changed:
            self.send_dv(self.cost_link)
        else:
            print("table did not change so no need to send anything")

    def get_next_hop(self, destination):
        if destination in self.table:
            next_hop = self.table[destination][1]
        else:
            next_hop = -1
        print("t =", self.get_time(), "; node", self.id, "; get_next_hop(", destination, ") returns", next_hop)
        return next_hop

    def update_table(self):
        max_hops = len(self.known_nodes)
        print("update_table:")

        new_table = {}
        new_table[self.id] = [0, self.id, 0]

        for neighbor in self.cost_link:
            cost_to_neighbor = self.cost_link[neighbor]
            print("   to", neighbor, "by direct link =", cost_to_neighbor)

            options = {}
            options[neighbor] = [0, 0]
            if neighbor in self.neighbor_dv:
                dv = self.neighbor_dv[neighbor]
                for dest in dv:
                    options[dest] = dv[dest]

            for dest in options:
                if dest == self.id:
                    continue
                cost = cost_to_neighbor + options[dest][0]
                hops = options[dest][1] + 1
                if hops >= max_hops:
                    #print("   to", dest, "through", neighbor, "skipped,", hops, "hops is too many (loop)")
                    continue
                #print("   to", dest, "through", neighbor, "=", cost_to_neighbor, "+", options[dest][0], "=", cost)

                if dest not in new_table:
                    new_table[dest] = [cost, neighbor, hops]
                elif cost < new_table[dest][0]:
                    new_table[dest] = [cost, neighbor, hops]
                elif cost == new_table[dest][0] and hops < new_table[dest][2]:
                    new_table[dest] = [cost, neighbor, hops]

        # neighbors only see cost and hop so only compre those
        changed = False
        if len(self.table) != len(new_table):
            changed = True
        for dest in new_table:
            if dest not in self.table:
                changed = True
            elif self.table[dest][0] != new_table[dest][0]:
                changed = True
            elif self.table[dest][2] != new_table[dest][2]:
                changed = True

        self.table = new_table
        print("changed:", changed)
        print("new table:", self.table)
        return changed

    # send my distance vector to each neighbor in neighbors
    def send_dv(self, neighbors):
        self.seq += 1

        dv = {}
        for dest in self.table:
            cost = self.table[dest][0]
            hops = self.table[dest][2]
            dv[dest] = [cost, hops]

        msg = {}
        msg["from"] = self.id
        msg["time"] = self.get_time()
        msg["seq"] = self.seq
        msg["dv"] = dv
        m = json.dumps(msg)

        for neighbor in neighbors:
            self.send_to_neighbor(neighbor, m)
