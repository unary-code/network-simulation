#ifndef ROUTINGPROTOCOLIMPL_H
#define ROUTINGPROTOCOLIMPL_H

#include "RoutingProtocol.h"
#include "Node.h"

// The different kinds of timers we can have.
enum eTimerData {
  PINGS,
  FRESH,
  DV_UPDATE,
};

// The data we document for each port.
typedef struct status {
  unsigned int cost;
  unsigned int last_refreshed;
  unsigned short router_id;
}__attribute__((packed)) status;

// The data we store for each dv_table entry
// DV_table[i][port] is this entry for router i
// through the router at port port
typedef struct dv_entry {
  unsigned int cost;
  unsigned int last_refreshed;
}__attribute((packed)) dv_entry;

// The data we store for each routing table entry.
typedef struct router {
  unsigned short next_hop;
  unsigned int cost;
}__attribute__((packed)) router;

class RoutingProtocolImpl : public RoutingProtocol {
  public:
    RoutingProtocolImpl(Node *n);
    ~RoutingProtocolImpl();

    void init(unsigned short num_ports, unsigned short router_id, eProtocolType protocol_type);
    // As discussed in the assignment document, your RoutingProtocolImpl is
    // first initialized with the total number of ports on the router,
    // the router's ID, and the protocol type (P_DV or P_LS) that
    // should be used. See global.h for definitions of constants P_DV
    // and P_LS.

    void handle_alarm(void *data);
    // As discussed in the assignment document, when an alarm scheduled by your
    // RoutingProtoclImpl fires, your RoutingProtocolImpl's
    // handle_alarm() function will be called, with the original piece
    // of "data" memory supplied to set_alarm() provided. After you
    // handle an alarm, the memory pointed to by "data" is under your
    // ownership and you should free it if appropriate.

    void recv(unsigned short port, void *packet, unsigned short size);
    // When a packet is received, your recv() function will be called
    // with the port number on which the packet arrives from, the
    // pointer to the packet memory, and the size of the packet in
    // bytes. When you receive a packet, the packet memory is under
    // your ownership and you should free it if appropriate. When a
    // DATA packet is created at a router by the simulator, your
    // recv() function will be called for such DATA packet, but with a
    // special port number of SPECIAL_PORT (see global.h) to indicate
    // that the packet is generated locally and not received from 
    // a neighbor router.

 private:
    Node *sys; // To store Node object; used to access GSR9999 interfaces 
    unsigned short id; // This router's id.
    eProtocolType protocol; // The protocol this router is using.
    unsigned short numports; // Then number of ports we have
    vector<status> *port_status; // Map of ports to their costs to their neighbors and last-refreshed
    unordered_map<unsigned short, vector<dv_entry> *> *DV_table; // Map of routerIds to neighbor costs
    unordered_map<unsigned short, router> *routing_table; // Map of routerIds to port used + cost
    void handle_data_packet(void *packet, unsigned short size); // handler for a data packet
    void handle_ping_packet(unsigned short port, void *packet); // handler for a ping packet
    void handle_pong_packet(unsigned short port, void *packet); // handler for a pong packet
    void handle_DV_packet(unsigned short port, void *packet, unsigned short size); // handles a dv packet
    void send_ping_packet(unsigned short port); // Helper method that sends a ping packet to the desired port
    void send_ping_packets(); // Helper method that sends ping packets to every port
    void check_freshness(); // Called every second to check if port statuses and dv_entries are still fresh.
    unsigned short update_routing_table(unsigned short router_id); // Updates the routing table at entry id given the dv_table at entry id
    void send_dv_updates(); // Sends the proper DV to all neighbors
    void print_dv_table(); // Helper method for debugging that displays the router's dv table.
    void print_routing_table(); // Helper method for debugging that displays the router's routing table.
};

#endif

