#ifndef DHCP_SERVER_H
#define DHCP_SERVER_H

#include "lwip/ip_addr.h"
#include "lwip/netif.h"

/* Starts the DHCP server on the given netif (call with lwIP lock held, after its address is set).
 * Leases .16 .. .23 on the netif's subnet; NAKs requests for any other address. */
void dhcp_server_start(struct netif *netif);

/* Prints queued OFFER/ACK/NAK log lines. Call from the main loop, not with the lwIP lock held. */
void dhcp_server_poll(void);

#endif
