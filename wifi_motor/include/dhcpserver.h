#ifndef DHCPSERVER_H
#define DHCPSERVER_H

#include <stdbool.h>
#include "lwip/ip4_addr.h"

// Minimal DHCP server so clients joining the Pico's access point get an address.
// Hands out server_ip's subnet .16 through .23. Call with the lwIP lock held.
bool dhcp_server_start(const ip4_addr_t *server_ip, const ip4_addr_t *netmask);

#endif
