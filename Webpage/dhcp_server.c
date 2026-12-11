// DHCP server for the Pico W access point (lwIP raw UDP API), taken from wifi_motor.
// Handles DISCOVER -> OFFER, REQUEST -> ACK/NAK, and RELEASE. Leases .16 to .23 on the AP subnet.

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "pico/time.h"
#include "lwip/ip.h"
#include "lwip/netif.h"
#include "lwip/udp.h"

#include "dhcp_server.h"

#define DHCP_SERVER_PORT    67
#define DHCP_CLIENT_PORT    68
#define DHCP_FIRST_HOST     16
#define DHCP_MAX_LEASES     8
#define DHCP_LEASE_SECS     (24 * 60 * 60)
#define DHCP_OFFER_HOLD_MS  30000

enum {
    DHCPDISCOVER = 1,
    DHCPOFFER    = 2,
    DHCPREQUEST  = 3,
    DHCPACK      = 5,
    DHCPNAK      = 6,
    DHCPRELEASE  = 7,
};

enum {
    OPT_PAD          = 0,
    OPT_SUBNET_MASK  = 1,
    OPT_ROUTER       = 3,
    OPT_DNS          = 6,
    OPT_REQUESTED_IP = 50,
    OPT_LEASE_TIME   = 51,
    OPT_MSG_TYPE     = 53,
    OPT_SERVER_ID    = 54,
    OPT_END          = 255,
};

typedef struct __attribute__((packed)) {
    uint8_t  op;
    uint8_t  htype;
    uint8_t  hlen;
    uint8_t  hops;
    uint32_t xid;
    uint16_t secs;
    uint16_t flags;
    uint8_t  ciaddr[4];
    uint8_t  yiaddr[4];
    uint8_t  siaddr[4];
    uint8_t  giaddr[4];
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint8_t  options[312];  // starts with the 4-byte magic cookie
} dhcp_msg_t;

typedef struct {
    bool     used;
    uint8_t  mac[6];
    uint32_t expiry_ms;
} lease_t;

static const uint8_t magic_cookie[4] = {99, 130, 83, 99};

static struct udp_pcb *dhcp_pcb;
static ip4_addr_t server_ip;
static ip4_addr_t netmask;
static lease_t leases[DHCP_MAX_LEASES];

// lwIP callbacks run in an interrupt here, so replies are queued and printed from the main loop.
#define LOG_LEN 8
typedef struct { uint8_t type, mac[6], ip[4]; } log_entry_t;
static log_entry_t log_q[LOG_LEN];
static volatile uint8_t log_head, log_tail;

static void log_reply(uint8_t type, const uint8_t *mac, const uint8_t *ip) {
    uint8_t next = (uint8_t)((log_head + 1) % LOG_LEN);
    if (next == log_tail) return;               // full: drop
    log_q[log_head].type = type;
    memcpy(log_q[log_head].mac, mac, 6);
    memcpy(log_q[log_head].ip, ip, 4);
    log_head = next;
}

void dhcp_server_poll(void) {
    while (log_tail != log_head) {
        const log_entry_t *e = &log_q[log_tail];
        printf("DHCP: %s %02x:%02x:%02x:%02x:%02x:%02x -> %u.%u.%u.%u\n",
               e->type == DHCPOFFER ? "OFFER" : e->type == DHCPACK ? "ACK" : "NAK",
               e->mac[0], e->mac[1], e->mac[2], e->mac[3], e->mac[4], e->mac[5],
               e->ip[0], e->ip[1], e->ip[2], e->ip[3]);
        log_tail = (uint8_t)((log_tail + 1) % LOG_LEN);
    }
}

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

static uint32_t lease_addr(int slot) {
    return (server_ip.addr & netmask.addr) | lwip_htonl(DHCP_FIRST_HOST + slot);
}

// Returns the slot already held by mac, or claims a free/expired one. -1 if the pool is full.
static int lease_claim(const uint8_t *mac, uint32_t hold_ms) {
    uint32_t now = now_ms();
    int slot = -1;
    for (int i = 0; i < DHCP_MAX_LEASES; i++) {
        if (leases[i].used && memcmp(leases[i].mac, mac, 6) == 0) {
            slot = i;
            break;
        }
    }
    for (int i = 0; slot < 0 && i < DHCP_MAX_LEASES; i++) {
        if (!leases[i].used || (int32_t)(now - leases[i].expiry_ms) > 0) {
            slot = i;
        }
    }
    if (slot >= 0) {
        leases[slot].used = true;
        memcpy(leases[slot].mac, mac, 6);
        leases[slot].expiry_ms = now + hold_ms;
    }
    return slot;
}

static void lease_release(const uint8_t *mac) {
    for (int i = 0; i < DHCP_MAX_LEASES; i++) {
        if (leases[i].used && memcmp(leases[i].mac, mac, 6) == 0) {
            leases[i].used = false;
        }
    }
}

static const uint8_t *find_option(const dhcp_msg_t *msg, size_t options_len, uint8_t code) {
    const uint8_t *opt = msg->options + sizeof(magic_cookie);
    const uint8_t *end = msg->options + options_len;
    while (opt < end && *opt != OPT_END) {
        if (*opt == OPT_PAD) {
            opt++;
            continue;
        }
        if (opt + 2 > end || opt + 2 + opt[1] > end) {
            break;
        }
        if (*opt == code) {
            return opt;
        }
        opt += 2 + opt[1];
    }
    return NULL;
}

static uint8_t *put_option(uint8_t *opt, uint8_t code, uint8_t len, const void *data) {
    *opt++ = code;
    *opt++ = len;
    memcpy(opt, data, len);
    return opt + len;
}

static void send_reply(const dhcp_msg_t *req, uint8_t type, int slot, struct netif *netif) {
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, sizeof(dhcp_msg_t), PBUF_RAM);
    if (!p) {
        return;
    }
    dhcp_msg_t *msg = p->payload;
    memset(msg, 0, sizeof(*msg));
    msg->op = 2;  // BOOTREPLY
    msg->htype = 1;
    msg->hlen = 6;
    msg->xid = req->xid;
    msg->flags = req->flags;
    memcpy(msg->giaddr, req->giaddr, 4);
    memcpy(msg->chaddr, req->chaddr, sizeof(msg->chaddr));
    memcpy(msg->siaddr, &server_ip.addr, 4);
    if (slot >= 0) {
        uint32_t addr = lease_addr(slot);
        memcpy(msg->yiaddr, &addr, 4);
    }

    uint8_t *opt = msg->options;
    memcpy(opt, magic_cookie, sizeof(magic_cookie));
    opt += sizeof(magic_cookie);
    opt = put_option(opt, OPT_MSG_TYPE, 1, &type);
    opt = put_option(opt, OPT_SERVER_ID, 4, &server_ip.addr);
    if (type != DHCPNAK) {
        uint32_t lease_secs = lwip_htonl(DHCP_LEASE_SECS);
        opt = put_option(opt, OPT_LEASE_TIME, 4, &lease_secs);
        opt = put_option(opt, OPT_SUBNET_MASK, 4, &netmask.addr);
        opt = put_option(opt, OPT_ROUTER, 4, &server_ip.addr);
        opt = put_option(opt, OPT_DNS, 4, &server_ip.addr);
    }
    *opt++ = OPT_END;

    log_reply(type, req->chaddr, msg->yiaddr);

    pbuf_realloc(p, (u16_t)(opt - (uint8_t *)msg));
    udp_sendto_if(dhcp_pcb, p, IP_ADDR_BROADCAST, DHCP_CLIENT_PORT, netif);
    pbuf_free(p);
}

static void dhcp_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *src, u16_t port) {
    (void)arg;
    (void)pcb;
    (void)src;
    (void)port;

    struct netif *netif = ip_current_input_netif();
    dhcp_msg_t req;
    memset(&req, 0, sizeof(req));
    size_t len = pbuf_copy_partial(p, &req, sizeof(req), 0);
    pbuf_free(p);

    size_t header_len = offsetof(dhcp_msg_t, options);
    if (len < header_len + sizeof(magic_cookie) || req.op != 1 ||
        memcmp(req.options, magic_cookie, sizeof(magic_cookie)) != 0) {
        return;
    }
    size_t options_len = len - header_len;

    const uint8_t *type = find_option(&req, options_len, OPT_MSG_TYPE);
    if (!type || type[1] != 1) {
        return;
    }

    switch (type[2]) {
    case DHCPDISCOVER: {
        int slot = lease_claim(req.chaddr, DHCP_OFFER_HOLD_MS);
        if (slot >= 0) {
            send_reply(&req, DHCPOFFER, slot, netif);
        }
        break;
    }
    case DHCPREQUEST: {
        // A request naming a different server isn't meant for us.
        const uint8_t *sid = find_option(&req, options_len, OPT_SERVER_ID);
        if (sid && (sid[1] != 4 || memcmp(sid + 2, &server_ip.addr, 4) != 0)) {
            return;
        }
        int slot = lease_claim(req.chaddr, DHCP_LEASE_SECS * 1000u);
        if (slot < 0) {
            send_reply(&req, DHCPNAK, -1, netif);
            return;
        }
        uint32_t requested = 0;
        const uint8_t *req_ip = find_option(&req, options_len, OPT_REQUESTED_IP);
        if (req_ip && req_ip[1] == 4) {
            memcpy(&requested, req_ip + 2, 4);
        } else {
            memcpy(&requested, req.ciaddr, 4);
        }
        if (requested != 0 && requested != lease_addr(slot)) {
            send_reply(&req, DHCPNAK, -1, netif);
        } else {
            send_reply(&req, DHCPACK, slot, netif);
        }
        break;
    }
    case DHCPRELEASE:
        lease_release(req.chaddr);
        break;
    default:
        break;
    }
}

void dhcp_server_start(struct netif *netif) {
    server_ip = *netif_ip4_addr(netif);
    netmask = *netif_ip4_netmask(netif);
    memset(leases, 0, sizeof(leases));

    dhcp_pcb = udp_new();
    if (!dhcp_pcb) {
        return;
    }
    if (udp_bind(dhcp_pcb, IP_ANY_TYPE, DHCP_SERVER_PORT) != ERR_OK) {
        udp_remove(dhcp_pcb);
        dhcp_pcb = NULL;
        return;
    }
    udp_recv(dhcp_pcb, dhcp_recv, NULL);
}
