#include "RoutingProtocolImpl.h"
#include <netinet/in.h>
#include <set>

// If cost is INACTIVE for any port or dv entry, then it can be ignored.
#define INACTIVE 0

// Struct for the data passed to the timer.
typedef struct timer_ptr {
  eTimerData timer_type;
}__attribute__((packed)) timer_ptr;

// Allows us to easily parse packet headers.
typedef struct packet_header {
  char type; 
  char reserved; 
  unsigned short size;
  unsigned short source_id;
  unsigned short dest_id;
}__attribute__((packed)) packet_header;

// Ping Packet Struct (also used for Pong Packets)
typedef struct ping_packet {
  packet_header header;
  unsigned int time;
} __attribute__((packed)) ping_packet;

// A single dv_update entry
typedef struct dv_update {
  unsigned short router_id;
  unsigned short cost;
}__attribute__((packed)) dv_update;

typedef struct dv_packet {
  packet_header header;
  dv_update updates[0]; // Variable length, set when mallocing
}__attribute__((packed)) dv_packet;

typedef struct data_packet {
  packet_header header;
  char         *payload;
}__attribute__((packed)) data_packet;

RoutingProtocolImpl::RoutingProtocolImpl(Node *n) : RoutingProtocol(n) {
  sys = n;
  // add your own code
}

RoutingProtocolImpl::~RoutingProtocolImpl() {
  // Clean up initialized structs
  delete port_status;
  delete DV_table;
  delete routing_table;
}

void RoutingProtocolImpl::init(unsigned short num_ports, unsigned short router_id, eProtocolType protocol_type) {
  // Initialize these values we want forever.
  id = router_id;
  protocol = protocol_type;
  numports = num_ports;

  // port_status maps the port_id (index in the vector) to cost of sending
  // a packet through that port (the RTT), the last time the port was refreshed,
  // and the router_id of the neighbor connected via port port_id.
  port_status = new vector<status>(num_ports);
  for (int i = 0; i < num_ports; i++) {
    port_status->at(i).cost = INACTIVE;
    // INACTIVE is meaningless for these two, but set it because why not.
    port_status->at(i).last_refreshed = INACTIVE;
    port_status->at(i).router_id = INACTIVE;
  }
  
  // DV_table[A][port_id] is the cost of getting to node A via port port_id
  DV_table = new unordered_map<unsigned short, vector<dv_entry> *>();

  // routing_table[A] is a "2-tuple" containing the cost to get to
  // node A from this node and the next_hop to get to node A from this node
  routing_table = new unordered_map<unsigned short, router>();

  // Send initial ping packets to neighbors.
  send_ping_packets();

  // Set 1-second to check the freshness of the DV entries and the routing table.
  timer_ptr *refresh_data = (timer_ptr *) malloc(sizeof(timer_ptr));
  refresh_data->timer_type = FRESH;
  sys->set_alarm(this, 1000, refresh_data);

  // Set a 30-second timer to send DV periodic updates.
  timer_ptr *update_data = (timer_ptr *) malloc(sizeof(timer_ptr));
  update_data->timer_type = DV_UPDATE;
  sys->set_alarm(this, 30000, update_data);
}

void RoutingProtocolImpl::send_ping_packets() {
  // Send ping packets through each port.
  for (int i = 0; i < numports; i++) {
    send_ping_packet(i);
  }

  timer_ptr *data = (timer_ptr *) malloc(sizeof(timer_ptr));

  data->timer_type = PINGS;

  // Set a 10-second timer to resend the ping packets.
  sys->set_alarm(this, 10000, data);
}

void RoutingProtocolImpl::send_ping_packet(unsigned short port) {
  ping_packet *packet = (ping_packet *) malloc(sizeof(ping_packet));
  packet->header.type = PING;
  packet->header.source_id = htons(id);
  packet->header.size = htons(sizeof(ping_packet));
  packet->time = htonl(sys->time());

  sys->send(port, packet, sizeof(ping_packet));
}

void RoutingProtocolImpl::check_freshness() {
  // A flag to determine whether we need to send DV updates.
  bool needs_update = false;

  // Check the freshness of each port.
  for (int port = 0; port < numports; port++) {
    // If this port is considered active but hasn't been updated in the last 15 seconds, set it as INACTIVE.
    if (port_status->at(port).cost != INACTIVE && sys->time() - port_status->at(port).last_refreshed >= 15000) {
      // Our port is now dead, so set port_status[port]'s cost and router_id to INACTIVE.
      port_status->at(port).cost = INACTIVE;
      port_status->at(port).router_id = INACTIVE;

      // Will contain routers to remove from the DV table.
      vector<unsigned short> keys_to_remove;

      // Update the DV table.
      for (auto it = DV_table->begin(); it != DV_table->end(); it++) {
        unsigned short router_node = it->first;

        // Updates DV_table[x][neighbor port] to INACTIVE, for every node x in the network.
        it->second->at(port).cost = INACTIVE;

        // If port was a next_hop, then we need to update the routing table.
        if (routing_table->at(router_node).next_hop == port) {
          needs_update = true;
          unsigned short router_to_remove = update_routing_table(router_node);

          // Indicates whether router_to_remove is unreachable.
          if (router_to_remove != (unsigned short) -1) {
            keys_to_remove.push_back(router_to_remove);
          }
        }
      }

      // Remove the routers in the DV_table that can't be reached.
      for (auto key_to_remove_it = begin(keys_to_remove); key_to_remove_it != end(keys_to_remove); ++key_to_remove_it) {
        // if the value "key_to_remove_it" does exist as a key in DV_table,
        // then erase it as a key from DV_table.
        if (DV_table->find(*key_to_remove_it) != DV_table->end()) {
          delete(DV_table->at(*key_to_remove_it));
          DV_table->erase(*key_to_remove_it);
        }
      }
    }
  }

  // Will contain router to remove from the DV table.
  vector<unsigned short> keys_to_remove;

  // Check freshness for DV entries.
  for (auto it = DV_table->begin(); it != DV_table->end(); it++) {
    // Remove entries in the DV_table if they haven't been refreshed in 45 seconds.
    for (int port = 0; port < numports; port++) {
      if (it->second->at(port).cost != INACTIVE && sys->time() - it->second->at(port).last_refreshed >= 45000) {
        it->second->at(port).cost = INACTIVE;
        // If we were using port as a next_hop, we have to update the routing able.
        if (routing_table->at(it->first).next_hop == port) {
          needs_update = true;
          unsigned short router_to_remove = update_routing_table(it->first);
          if (router_to_remove != (unsigned short) -1) {
            keys_to_remove.push_back(router_to_remove);
          }
        }
      }
    }
  }

  // Remove the routers in the DV_table that were marked as unreachable.
  for (auto key_to_remove_it = begin(keys_to_remove); key_to_remove_it != end(keys_to_remove); ++key_to_remove_it) {
    // if the value "key_to_remove_it" does exist as a key in DV_table,
    // then erase it as a key from DV_table.
    if (DV_table->find(*key_to_remove_it) != DV_table->end()) {
      delete(DV_table->at(*key_to_remove_it));
      DV_table->erase(*key_to_remove_it);
    }
  }

  if (needs_update) {
    send_dv_updates();
  }

  // END OF check_freshness function, so we need to set another alarm
  // that will call handle_alarm
  timer_ptr *data = (timer_ptr *) malloc(sizeof(timer_ptr));
  data->timer_type = FRESH;

  sys->set_alarm(this, 1000, data);
}

// This does not require the entry to already exist in the routing table.
unsigned short RoutingProtocolImpl::update_routing_table(unsigned short router_id) {
  vector<dv_entry> *costs_to_router = DV_table->at(router_id);
  unsigned int min_cost = INFINITY_COST;
  unsigned short min_nbr = 0; 

  // Find the minimum cost to get to the router with id router_id
  // as well as the port with associated with that minimum cost.
  for (int port = 0; port < numports; port++) {
    unsigned int curr_cost = costs_to_router->at(port).cost;
    if (curr_cost != INACTIVE && curr_cost < min_cost) {
        min_cost = curr_cost;
        min_nbr = port;
    }
  }

  // Erase the router_id from the routing table.
  routing_table->erase(router_id);

  // Reinsert the router_id with the new min_cost and associated port_id
  if (min_cost != INFINITY_COST) {
    router newRout;
    newRout.cost = min_cost;
    newRout.next_hop = min_nbr;
    routing_table->insert(make_pair(router_id, newRout));
    return (unsigned short) (-1);
  }

  // If we made it here, then this means router_id is unreachable. So,
  // tell the caller of this function to delete router_id from the DV_table.
  return router_id;
}

void RoutingProtocolImpl::handle_alarm(void *data) {
  timer_ptr *ptr = (timer_ptr *) data;

  switch (ptr->timer_type)
  {
    case PINGS:
      send_ping_packets();
      break;
    case FRESH:
      check_freshness();
      break;
    case DV_UPDATE:
    {
      send_dv_updates();

      // Set a timer to resend DV updates after 30 seconds.
      timer_ptr *update_data = (timer_ptr *) malloc(sizeof(timer_ptr));
      update_data->timer_type = DV_UPDATE;
      sys->set_alarm(this, 30000, update_data);
      break;
    }
    default:
      cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Timer called with unknown data\n";
      break;
  }

  free(data);
}

void RoutingProtocolImpl::recv(unsigned short port, void *packet, unsigned short size) {
  packet_header *header = (packet_header *) packet;

  // Pretty sure this shouldn't happen
  if (ntohs(header->size) != size) {
    cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Incomplete Packet received!\n";
    return;
  }

  switch (header->type)
  {
  case DATA:
    handle_data_packet(packet, size);
    break;
  case PING:
    handle_ping_packet(port, packet);
    break;
  case PONG:
    handle_pong_packet(port, packet);
    break;
  case DV:
    if (protocol == P_DV) {
      handle_DV_packet(port, packet, size);
    } else {
      cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Recv DV packet when not in DV mode\n";
    }
    break;
  case LS:
    if (protocol == P_LS) {
      cout << "LS Not supported\n";
    } else {
      cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Recv LS packet when not in LS mode\n";
    }
    break;
  default:
    cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Unknown packet type!\n";
    break;
  }
}

void RoutingProtocolImpl::handle_data_packet(void *packet, unsigned short size) {
  data_packet *received_data_packet = (data_packet *) packet;
  short destination_id = ntohs(received_data_packet->header.dest_id);

  // Free the packet if this node is its destination.
  if (destination_id == id) {
    free(packet);
    return;
  }

  // If the destination is in the routing table, forward the packet.
  if (routing_table->find(destination_id) != routing_table->end()) {
    sys->send(routing_table->at(destination_id).next_hop, packet, size);
    return;
  }

  free(packet);
}

void RoutingProtocolImpl::handle_ping_packet(unsigned short port, void *packet) {
  ping_packet *received_ping_packet = (ping_packet *) packet;
  // Swap the type.
  received_ping_packet->header.type = PONG;

  // Put source into dest.
  received_ping_packet->header.dest_id = received_ping_packet->header.source_id;

  // Update source to be us.
  received_ping_packet->header.source_id = htons(id);
  sys->send(port, received_ping_packet, sizeof(ping_packet));
}

void RoutingProtocolImpl::handle_pong_packet(unsigned short port, void *packet) {
  ping_packet *received_pong_packet = (ping_packet *) packet;

  if (ntohs(received_pong_packet->header.dest_id) != id) {
    cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Received pong packet for incorrect router id: " << id << " pongId: " << ntohs(received_pong_packet->header.dest_id) << endl;
    free(packet);
    return;
  }

  // Calculating the RTT based on the ping and pong packets.
  unsigned int ping_pong_rtt = sys->time() - ntohl(received_pong_packet->time);
  unsigned short nbr_router = ntohs(received_pong_packet->header.source_id);

  // Get the difference between the current RTT and the previous RTT. diff could be negative!
  int diff = ping_pong_rtt - port_status->at(port).cost;
  
  // Update the port_status table for the port that the pong packet arrived from.
  port_status->at(port).cost = ping_pong_rtt;
  port_status->at(port).last_refreshed = sys->time();
  port_status->at(port).router_id = nbr_router;

  // A flag to determine whether we need to send DV updates.
  bool needs_update = false;
  
  // Update the DV table.
  for (auto it = DV_table->begin(); it != DV_table->end(); it++) {
    unsigned short router = it->first;
    vector<dv_entry> *costs_to_router = it->second;
    if (costs_to_router->at(port).cost != INACTIVE) {
      // Update the cost to get to node "router" via port "port"
      costs_to_router->at(port).cost += diff;

      // Update the routing table, if applicable.
      if ((routing_table->at(router).next_hop == port && diff != 0) || routing_table->at(router).cost > costs_to_router->at(port).cost) {
        needs_update = true;
        update_routing_table(router);
      }
    }
  }  

  // Don't have an entry for the neighbor router, so we create one.
  if (DV_table->find(nbr_router) == DV_table->end()) {
    DV_table->insert(make_pair(nbr_router, new vector<dv_entry>(numports)));
    DV_table->at(nbr_router)->at(port).cost = ping_pong_rtt;
    DV_table->at(nbr_router)->at(port).last_refreshed = sys->time();
    needs_update = true;
    update_routing_table(nbr_router);
  }
  // There is an entry for the neighbor router, so we update it.
  else {
    DV_table->at(nbr_router)->at(port).cost = ping_pong_rtt;
    DV_table->at(nbr_router)->at(port).last_refreshed = sys->time();
    
    // Update the routing table, if applicable.
    if (ping_pong_rtt < routing_table->at(nbr_router).cost || 
     (routing_table->at(nbr_router).next_hop == port && 
     routing_table->at(nbr_router).cost != ping_pong_rtt)) {
      needs_update = true;
      update_routing_table(nbr_router);
    }
  }

  if (needs_update) {
    send_dv_updates();
  }
  
  // free the packet since we no longer need it
  free(packet);
}

void RoutingProtocolImpl::handle_DV_packet(unsigned short port, void *packet, unsigned short size) {
  dv_packet *received_dv_packet = (dv_packet *) packet;

  // Error handling.
  if (ntohs(received_dv_packet->header.dest_id) != id) {
    cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Received dv packet for incorrect router id: " << id << " pongId: " << ntohs(received_dv_packet->header.dest_id) << endl;
    free(packet);
    return;
  }

  if (ntohs(received_dv_packet->header.source_id) != port_status->at(port).router_id) {
    cerr << "WARN " << id << ", " << sys->time()/1000.0 << ": Received dv packet on port " << port << " with id " << ntohs(received_dv_packet->header.source_id) << " but expected id " << port_status->at(port).router_id << endl;
    free(packet);
    return;
  }

  if ((size - sizeof(packet_header)) % sizeof(dv_update) != 0) {
    cerr << "ERROR " << id << ", " << sys->time()/1000.0 << ": Received dv packet with update size " << size - sizeof(packet_header) << ", which is not a multiple of " << sizeof(dv_update);
    free(packet);
    return;
  }

  // A flag to determine whether we need to send DV updates.
  bool needs_update = false;

  // Grab the number of DV updates from the DV packet.
  int num_updates = (size - sizeof(packet_header))/sizeof(dv_update);

  // The routers that are getting updated.
  set<unsigned short> updated_routers;

  // Iterate through each update.
  for (int i = 0; i < num_updates; i++) {
    unsigned short router = ntohs(received_dv_packet->updates[i].router_id);
    unsigned short nbr_cost = ntohs(received_dv_packet->updates[i].cost);

    // Ignore DV updates for this router as well as updates with infinite cost from Poison reverse
    if (router == id || nbr_cost == INFINITY_COST) continue;
    updated_routers.insert(router);

    // The new cost to router is the cost to the neighbor router plus the cost from the
    // neighbor router to router "router"
    unsigned short cost = port_status->at(port).cost + nbr_cost;

    // No entry in the DV table for router "router"
    if (DV_table->find(router) == DV_table->end()) {
      DV_table->insert(make_pair(router, new vector<dv_entry>(numports)));
      DV_table->at(router)->at(port).cost = cost;
      DV_table->at(router)->at(port).last_refreshed = sys->time();
      needs_update = true;
      update_routing_table(router);
    } 
    // There is an entry in the DV table for router "router"
    else {
      DV_table->at(router)->at(port).cost = cost;
      DV_table->at(router)->at(port).last_refreshed = sys->time();
      
      // Update the routing table, if applicable.
      if (cost < routing_table->at(router).cost || (routing_table->at(router).next_hop == port && routing_table->at(router).cost != cost)) {
        needs_update = true;
        update_routing_table(router);
      }
    }
  }

  // Any routers which we did not update in the message (except the router which sent the packet)
  // should have their dv_table entry through that port set to inactive.
  vector<unsigned short> keys_to_remove;
  for (auto it = DV_table->begin(); it != DV_table->end(); it++) {
    if (updated_routers.count(it->first) == 0 && it->second->at(port).cost != INACTIVE && it->first != port_status->at(port).router_id) {
      it->second->at(port).cost = INACTIVE;
      it->second->at(port).last_refreshed = sys->time();
      if (routing_table->at(it->first).next_hop == port) {
        needs_update = true;
        unsigned short router_to_remove = update_routing_table(it->first);

          // Indicates whether router_to_remove is unreachable.
          if (router_to_remove != (unsigned short) -1) {
            keys_to_remove.push_back(router_to_remove);
          }
      } 
    }
  }

  // Remove the routers in the DV_table that can't be reached.
  for (auto key_to_remove_it = begin(keys_to_remove); key_to_remove_it != end(keys_to_remove); ++key_to_remove_it) {
    // if the value "key_to_remove_it" does exist as a key in DV_table,
    // then erase it as a key from DV_table.
    if (DV_table->find(*key_to_remove_it) != DV_table->end()) {
      delete(DV_table->at(*key_to_remove_it));
      DV_table->erase(*key_to_remove_it);
    }
  }

  // Free the DV update packet.
  free(packet);

  if (needs_update) {
    send_dv_updates();
  }
}

void RoutingProtocolImpl::send_dv_updates() {
  unsigned short size = sizeof(dv_packet) + routing_table->size() * sizeof(dv_update);

  // Send DV updates on each port (to each neighbor)
  for (int port = 0; port < numports; port++) {
    // Do not send DV updates to inactive ports.
    if (port_status->at(port).cost == INACTIVE)
      continue;

    // Construct a DV packet.
    dv_packet *pack = (dv_packet *) malloc(size);
    pack->header.type = DV;
    pack->header.size = htons(size);
    pack->header.source_id = htons(id);
    pack->header.dest_id = htons(port_status->at(port).router_id);
    int i = 0;

    // Add each DV entry to the packet.
    for (auto it = routing_table->begin(); it != routing_table->end(); it++) {
      // This is the Poison reverse case.
      if (it->second.next_hop == port) {
        pack->updates[i].router_id = htons(it->first);
        pack->updates[i].cost = htons(INFINITY_COST);
      } 
      // Construct a normal DV packet.
      else {
        pack->updates[i].router_id = htons(it->first);
        pack->updates[i].cost = htons(it->second.cost);
      }
      i++;
    }
    sys->send(port, pack, size);
  }
}

// Helper method for debugging
void RoutingProtocolImpl::print_dv_table() {
  cout << "Router " << id << "'s dv table:\n";
  for (auto it = DV_table->begin(); it != DV_table->end(); it++) {
    cout << "Router: " << it->first << ", entries: ";
    for (int i = 0; i < numports; i++) {
      if (it->second->at(i).cost != INACTIVE)
        cout << "(port " << i << " cost " << it->second->at(i).cost << ")";
    }
    cout << endl;
  }
}

// Helper method for debugging
void RoutingProtocolImpl::print_routing_table() {
  cout << "Router " << id << "'s table:\n";
  for (auto it = routing_table->begin(); it != routing_table->end(); it++) {
    cout << "Router: " << it->first << ", port: " << it->second.next_hop << ", cost: " << it->second.cost << endl;
  } 
}