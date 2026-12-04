// sudo apt update && sudo apt install libpcap-dev
// compile with gcc -lpcap option if using pcap header file.

#ifndef __linux__
#include<net/if_dl.h>
#endif

#include<netinet/if_ether.h> // struct ethhdr
#include<netinet/in.h> // Defines Internet address family structures like sockaddr_in (IPv4) and sockaddr_in6 (IPv6), alongside protocol constants (IPPROTO_TCP, IPPROTO_UDP) and byte-order conversion utilities (htonl, htons)
#include<netinet/ip.h> // Provide low-level IPv4 and IPv6 packet header structures for raw socket development.

#define __FAVOR_BSD
#include<netinet/udp.h> // Defines the udphdr structure for inspecting or building raw UDP datagrams.
#include<stdio.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<errno.h>
#include<poll.h>
#include<ifaddrs.h>
#include<sys/random.h>
#include<signal.h>
#include"common.h"
#include"processlease.h"


/*
 * Generate random 32 bit transaction ID
 */
uint32_t generate_xid(void) {
    uint32_t xid = 0;
    if (getrandom(&xid, sizeof(xid), 0) != sizeof(xid)) {
        perror("getrandom failed");
        return 0x12345678; // Fallback
    }
    return xid;
}


/*
 * Get MAC address of given link(dev_name)
 */
static int get_mac_address(char *dev_name, u_int8_t *mac) {
    struct ifreq s;
    int fd = socket(PF_INET, SOCK_DGRAM, IPPROTO_IP);
    int result;

    // destination, source
    strcpy(s.ifr_name, dev_name);

    // system call that lets user-space programs communicate directly with kernel device drivers to perform operations not covered by standard file calls like configuring hardware registers, setting serial port baud rates, or querying terminal window sizes.
    result = ioctl(fd, SIOCGIFHWADDR, &s);
    close(fd);
    if (result != 0)
        return -1;

    memcpy((void *)mac, s.ifr_addr.sa_data, 6);
    return 0;

}

// Standard 16-bit one's complement IPv4 header checksum
uint16_t calculate_ip_checksum(void *vdata, size_t length) {
    uint16_t *data = (uint16_t *)vdata;
    uint32_t sum = 0;

    for (size_t i = 0; i < length / 2; i++) {
        sum += ntohs(data[i]);
    }
    if (length % 2 == 1) {
        sum += ((uint8_t *)vdata)[length - 1] << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return htons((uint16_t)(~sum));
}

size_t build_dhcp_discover(uint8_t *buffer, const uint8_t *client_mac, uint32_t xid) {
    // fills the first 1,500 bytes of memory pointed to by buffer with zeros.
    memset(buffer, 0, 1500);

    // Pointers to each layer inside the single buffer
    struct ethhdr *eth  = (struct ethhdr *)buffer;
    struct iphdr  *ip   = (struct iphdr *)(buffer + sizeof(struct ethhdr));
    struct udphdr *udp  = (struct udphdr *)(buffer + sizeof(struct ethhdr) + sizeof(struct iphdr));
    dhcp_t *dhcp = (dhcp_t *)(buffer + sizeof(struct ethhdr) + sizeof(struct iphdr) + sizeof(struct udphdr));

    // ---------------------------------------------------------
    // 1. DHCP PAYLOAD (300 Bytes)
    // ---------------------------------------------------------
    dhcp->opcode           = 1;              // 1 = BOOTREQUEST
    dhcp->htype        = 1;              // 1 = Ethernet
    dhcp->hlen         = 6;              // MAC address length
    dhcp->hops         = 0;
    dhcp->xid          = htonl(xid);     // Random Transaction ID
    dhcp->secs         = 0;
    dhcp->flags        = htons(0x8000);  // Broadcast flag (tells server to broadcast reply)
    dhcp->ciaddr       = 0;
    dhcp->yiaddr       = 0;
    dhcp->siaddr       = 0;
    dhcp->giaddr       = 0;
    memcpy(dhcp->chaddr, client_mac, 6); // Client MAC inside DHCP payload
    dhcp->magic_cookie = htonl(DHCP_MAGIC_COOKIE);

    // DHCP TLV Options
    int opt = 0;
    // Option 53: DHCP Message Type = 1 (DHCPDISCOVER)
    dhcp->options[opt++] = 53;
    dhcp->options[opt++] = 1;
    dhcp->options[opt++] = 1;

    // Option 55: Parameter Request List (Subnet Mask, Router, DNS)
    dhcp->options[opt++] = 55;
    dhcp->options[opt++] = 3;
    dhcp->options[opt++] = 1;  // Subnet Mask
    dhcp->options[opt++] = 3;  // Default Gateway
    dhcp->options[opt++] = 6;  // DNS Server

    // Option 255: End Option
    dhcp->options[opt++] = 255;

    size_t dhcp_len = sizeof(struct dhcp) + opt;
    size_t udp_len = sizeof(struct udphdr) + dhcp_len;
    size_t ip_len = sizeof(struct iphdr) + udp_len;
    size_t total_len = sizeof(struct ethhdr) + ip_len;

    // ---------------------------------------------------------
    // 2. UDP HEADER (8 Bytes)
    // ---------------------------------------------------------
    udp->source = htons(68);             // DHCP Client Port
    udp->dest   = htons(67);             // DHCP Server Port
    udp->len    = htons(udp_len);        // UDP header + DHCP payload
    udp->check  = 0;                     // Optional in IPv4 (0 = disabled, avoids pseudo-header math)

    // ---------------------------------------------------------
    // 3. IPv4 HEADER (20 Bytes)
    // ---------------------------------------------------------
    ip->ihl      = 5;                    // 5 * 32-bit words = 20 bytes
    ip->version  = 4;                    // IPv4
    ip->tos      = 0;
    ip->tot_len  = htons(ip_len);        // IP header + UDP header + DHCP payload
    ip->id       = htons(0x1234);        // Identification
    ip->frag_off = 0;
    ip->ttl      = 64;                   // Standard Time-To-Live
    ip->protocol = IPPROTO_UDP;          // Next layer is UDP (17)
    ip->saddr    = inet_addr("0.0.0.0");         // Client has no IP yet
    ip->daddr    = inet_addr("255.255.255.255"); // Limited Broadcast
    ip->check    = 0;                    // Must be 0 before calculating checksum
    ip->check    = calculate_ip_checksum(ip, sizeof(struct iphdr));

    // ---------------------------------------------------------
    // 4. ETHERNET HEADER (14 Bytes)
    // ---------------------------------------------------------
    memset(eth->h_dest, 0xFF, 6);        // Broadcast MAC: FF:FF:FF:FF:FF:FF
    memcpy(eth->h_source, client_mac, 6);// Client's MAC address
    eth->h_proto = htons(ETH_P_IP);      // Next layer is IPv4 (0x0800)

    return total_len;
}

size_t build_dhcp_request(uint8_t *buffer, ip4_t yiaddr, ip4_t siaddr, const uint8_t *client_mac, uint32_t xid) {
    memset(buffer, 0, 1500);

    // Pointers to each layer inside the single buffer
    struct ethhdr *eth  = (struct ethhdr *)buffer;
    struct iphdr  *ip   = (struct iphdr *)(buffer + sizeof(struct ethhdr));
    struct udphdr *udp  = (struct udphdr *)(buffer + sizeof(struct ethhdr) + sizeof(struct iphdr));
    dhcp_t *dhcp = (dhcp_t *)(buffer + sizeof(struct ethhdr) + sizeof(struct iphdr) + sizeof(struct udphdr));

    // ---------------------------------------------------------
    // 1. DHCP PAYLOAD (300 Bytes)
    // ---------------------------------------------------------
    dhcp->opcode       = 1;              // 1 = BOOTREQUEST
    dhcp->htype        = 1;              // 1 = Ethernet
    dhcp->hlen         = 6;              // MAC address length
    dhcp->hops         = 0;
    dhcp->xid          = htonl(xid);     // Random Transaction ID
    dhcp->secs         = 0;
    dhcp->flags        = htons(0x8000);  // Broadcast flag (tells server to broadcast reply)
    dhcp->ciaddr       = 0; // (Client IP): Must be 0 (0.0.0.0) during initial selection. Even though you were offered an IP, you do not own it yet—you put the offered IP inside Option 50 (Requested IP Address) instead. (Note: ciaddr is only set to your current IP during a lease renewal or rebinding, when Option 50 is omitted).
    dhcp->yiaddr       = 0; // (Your IP): Always 0 in client-to-server messages. Only the server fills this in (DHCPOFFER and DHCPACK).
    dhcp->siaddr       = 0; //  (Next Server IP): Always 0 in client requests. Used by servers for TFTP/PXE boot server addresses.
    dhcp->giaddr       = 0;
    memcpy(dhcp->chaddr, client_mac, 6); // Client MAC inside DHCP payload
    dhcp->magic_cookie = htonl(DHCP_MAGIC_COOKIE);

    // DHCP TLV Options
    int opt = 0;
    // Option 53: DHCP Message Type = 3 (DHCPREQUEST)
    dhcp->options[opt++] = 53;
    dhcp->options[opt++] = 1;
    dhcp->options[opt++] = 3;

    // Option 50: Requested IP address
    dhcp->options[opt++] = 50;
    dhcp->options[opt++] = 4;
    memcpy(&dhcp->options[opt], &yiaddr, 4);
    opt += 4;

    // Option 54: IP address of chosen DHCP server.
    dhcp->options[opt++] = 54;
    dhcp->options[opt++] = 4;
    memcpy(&dhcp->options[opt], &siaddr, 4);
    opt += 4;


    // Option 255: End Option
    dhcp->options[opt++] = 255;

    size_t dhcp_len = sizeof(struct dhcp) + opt;
    size_t udp_len = sizeof(struct udphdr) + dhcp_len;
    size_t ip_len = sizeof(struct iphdr) + udp_len;
    size_t total_len = sizeof(struct ethhdr) + ip_len;

    // ---------------------------------------------------------
    // 2. UDP HEADER (8 Bytes)
    // ---------------------------------------------------------
    udp->source = htons(68);             // DHCP Client Port
    udp->dest   = htons(67);             // DHCP Server Port
    udp->len    = htons(udp_len);        // UDP header + DHCP payload
    udp->check  = 0;                     // Optional in IPv4 (0 = disabled, avoids pseudo-header math)

    // ---------------------------------------------------------
    // 3. IPv4 HEADER (20 Bytes)
    // ---------------------------------------------------------
    ip->ihl      = 5;                    // 5 * 32-bit words = 20 bytes
    ip->version  = 4;                    // IPv4
    ip->tos      = 0;
    ip->tot_len  = htons(ip_len);        // IP header + UDP header + DHCP payload
    ip->id       = htons(0x1234);        // Identification
    ip->frag_off = 0;
    ip->ttl      = 64;                   // Standard Time-To-Live
    ip->protocol = IPPROTO_UDP;          // Next layer is UDP (17)
    ip->saddr    = inet_addr("0.0.0.0");         // Client has no IP yet
    ip->daddr    = inet_addr("255.255.255.255"); // Limited Broadcast
    ip->check    = 0;                    // Must be 0 before calculating checksum
    ip->check    = calculate_ip_checksum(ip, sizeof(struct iphdr));

    // ---------------------------------------------------------
    // 4. ETHERNET HEADER (14 Bytes)
    // ---------------------------------------------------------
    memset(eth->h_dest, 0xFF, 6);        // Broadcast MAC: FF:FF:FF:FF:FF:FF
    memcpy(eth->h_source, client_mac, 6);// Client's MAC address
    eth->h_proto = htons(ETH_P_IP);      // Next layer is IPv4 (0x0800)

    return total_len;
}

typedef enum {
    STATE_INIT,
    STATE_SELECTING,
    STATE_REQUESTING,
    STATE_BOUND,
    STATE_RENEWING,
    STATE_REBINDING
} dhcp_state_t;

typedef struct {
    int sock;
    struct sockaddr_ll sll;
    char dev[IFNAMSIZ];
    u_int8_t mac[6];

    dhcp_state_t state;
    uint32_t xid;
    int retry_count;

    // Raw header fields preserved for build_dhcp_request()
    uint32_t offered_ip_raw;
    uint32_t server_ip_raw;

    // Parsed lease parameters
    struct dhcp_lease lease;

    // Monotonic deadlines (ms)
    uint64_t next_timer_ms;
    uint64_t t1_ms;
    uint64_t t2_ms;
    uint64_t exp_ms;
} dhcp_client_t;

typedef struct {
    uint8_t msg_type;
    uint32_t subnet_mask;
    uint32_t gateway;
    uint32_t dns_server;
    uint32_t server_id;
    uint32_t lease_time;
    bool has_subnet;
    bool has_gateway;
    bool has_dns;
    bool has_lease_time;
} parsed_options_t;

static volatile sig_atomic_t keep_running = 1;

static void handle_sigint(int sig) {
    (void)sig;
    keep_running = 0;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static uint64_t half_remaining_ms(uint64_t now, uint64_t target) {
    if (target <= now) return 0;
    uint64_t half = (target - now) / 2;
    // RFC 2131 specifies a 60,000 ms floor; 1,000 ms keeps short lab leases responsive
    return (half < 1000ULL) ? 1000ULL : half;
}

/* Walk DHCP TLV options safely within packet bounds */
static void parse_dhcp_options(const uint8_t *opts, size_t max_len, parsed_options_t *out) {
    memset(out, 0, sizeof(*out));
    size_t i = 0;

    while (i < max_len) {
        uint8_t code = opts[i++];
        if (code == DHCP_OPT_PAD) continue;
        if (code == DHCP_OPT_END) break;

        if (i >= max_len) break;
        uint8_t len = opts[i++];
        if (i + len > max_len) break;

        if (code == DHCP_OPT_MSG_TYPE && len == 1) {
            out->msg_type = opts[i];
        } else if (code == DHCP_OPT_SUBNET && len == 4) {
            memcpy(&out->subnet_mask, &opts[i], 4);
            out->subnet_mask = ntohl(out->subnet_mask);
            out->has_subnet = true;
        } else if (code == DHCP_OPT_ROUTER && len >= 4) {
            memcpy(&out->gateway, &opts[i], 4);
            out->gateway = ntohl(out->gateway);
            out->has_gateway = true;
        } else if (code == DHCP_OPT_DNS && len >= 4) {
            memcpy(&out->dns_server, &opts[i], 4);
            out->dns_server = ntohl(out->dns_server);
            out->has_dns = true;
        } else if (code == DHCP_OPT_LEASE && len == 4) {
            memcpy(&out->lease_time, &opts[i], 4);
            out->lease_time = ntohl(out->lease_time);
            out->has_lease_time = true;
        } else if (code == DHCP_OPT_SERVERID && len == 4) {
            memcpy(&out->server_id, &opts[i], 4);
            out->server_id = ntohl(out->server_id);
        }

        i += len;
    }
}

static int send_discover_pkt(dhcp_client_t *ctx) {
    uint8_t tx_buf[1500];
    memset(tx_buf, 0, sizeof(tx_buf));

    size_t packet_len = build_dhcp_discover(tx_buf, ctx->mac, ctx->xid);
    ssize_t sent = sendto(ctx->sock, tx_buf, packet_len, 0,
                          (struct sockaddr *)&ctx->sll, sizeof(ctx->sll));
    if (sent < 0) {
        perror("sendto DHCPDISCOVER failed");
        return -1;
    }
    PRINT(VERBOSE_LEVEL_INFO, "Sent DHCPDISCOVER (%zd bytes) via %s (XID: 0x%08x)\n",
          sent, ctx->dev, ctx->xid);
    return 0;
}

static int send_request_pkt(dhcp_client_t *ctx, const char *phase) {
    uint8_t tx_buf[1500];
    memset(tx_buf, 0, sizeof(tx_buf));

    size_t packet_len = build_dhcp_request(tx_buf, ctx->offered_ip_raw,
                                           ctx->server_ip_raw, ctx->mac, ctx->xid);
    ssize_t sent = sendto(ctx->sock, tx_buf, packet_len, 0,
                          (struct sockaddr *)&ctx->sll, sizeof(ctx->sll));
    if (sent < 0) {
        perror("sendto DHCPREQUEST failed");
        return -1;
    }
    PRINT(VERBOSE_LEVEL_INFO, "Sent DHCPREQUEST [%s] (%zd bytes) via %s (XID: 0x%08x)\n",
          phase, sent, ctx->dev, ctx->xid);
    return 0;
}

/* Handle timer expirations (retransmissions, T1 renew, T2 rebind, lease expiry) */
static void on_timeout(dhcp_client_t *ctx) {
    uint64_t now = now_ms();
    switch(ctx->state) {
    case STATE_INIT:
        ctx->xid = generate_xid();
        ctx->retry_count = 0;
        send_discover_pkt(ctx);
        ctx->state = STATE_SELECTING;
        ctx->next_timer_ms = now + 2000ULL;
        break;

    case STATE_SELECTING: {
        ctx->retry_count++;
        int shift = (ctx->retry_count > 4) ? 4 : ctx->retry_count;
        uint64_t backoff = 2000ULL << shift; // 4s, 8s, 16s, 32s cap
        PRINT(VERBOSE_LEVEL_INFO, "No DHCPOFFER received; retrying DISCOVER (attempt %d)\n",
              ctx->retry_count + 1);
        send_discover_pkt(ctx);
        ctx->next_timer_ms = now + backoff;
        break;
    }

    case STATE_REQUESTING:
        if(ctx->retry_count > 4) {
            PRINT(VERBOSE_LEVEL_ERROR, "DHCPREQUEST timed out; restarting DORA\n");
            ctx->state = STATE_INIT;
            ctx->next_timer_ms = now;
        } else {
            ctx->retry_count++;
            send_request_pkt(ctx, "SELECTING-RETRY");
            ctx->next_timer_ms = now + 2000ULL;
        }
        break;

    case STATE_BOUND:
        PRINT(VERBOSE_LEVEL_INFO, "T1 timer fired -> entering RENEWING state\n");
        ctx->xid = generate_xid();
        ctx->state = STATE_RENEWING;
        send_request_pkt(ctx, "RENEWING");
        ctx->next_timer_ms = now + half_remaining_ms(now, ctx->t2_ms);
        if (ctx->next_timer_ms > ctx->t2_ms) ctx->next_timer_ms = ctx->t2_ms;
        break;

    case STATE_RENEWING:
        if (now >= ctx->t2_ms) {
            PRINT(VERBOSE_LEVEL_INFO, "T2 timer fired -> entering REBINDING state\n");
            ctx->state = STATE_REBINDING;
            send_request_pkt(ctx, "REBINDING");
            ctx->next_timer_ms = now + half_remaining_ms(now, ctx->exp_ms);
            if (ctx->next_timer_ms > ctx->exp_ms) ctx->next_timer_ms = ctx->exp_ms;
        } else {
            send_request_pkt(ctx, "RENEWING-RETRY");
            ctx->next_timer_ms = now + half_remaining_ms(now, ctx->t2_ms);
            if (ctx->next_timer_ms > ctx->t2_ms) ctx->next_timer_ms = ctx->t2_ms;
        }
        break;

    case STATE_REBINDING:
        if (now >= ctx->exp_ms) {
            PRINT(VERBOSE_LEVEL_ERROR, "Lease expired! Clearing IP on %s and restarting DORA\n",
                  ctx->dev);
            clear_net_config(ctx->dev);
            ctx->state = STATE_INIT;
            ctx->next_timer_ms = now;
        } else {
            send_request_pkt(ctx, "REBINDING-RETRY");
            ctx->next_timer_ms = now + half_remaining_ms(now, ctx->exp_ms);
            if (ctx->next_timer_ms > ctx->exp_ms) ctx->next_timer_ms = ctx->exp_ms;
        }
        break;
    }
}

/* Handle incoming packets from AF_PACKET socket */
static void on_packet(dhcp_client_t *ctx) {
    uint8_t rx_buf[1500];
    struct sockaddr_ll src_addr;
    socklen_t addr_len = sizeof(src_addr);

    ssize_t bytes_received = recvfrom(ctx->sock, rx_buf, sizeof(rx_buf), 0,
                                      (struct sockaddr *)&src_addr, &addr_len);
    if (bytes_received < 0) {
        if (errno != EINTR && errno != EAGAIN) perror("recvfrom failed");
        return;
    }

    // 1. Ignore our own outgoing frames echoed back by ETH_P_ALL
    if (src_addr.sll_pkttype == PACKET_OUTGOING) return;

    // 2. Validate Ethernet -> IPv4 -> UDP -> DHCP headers
    size_t min_len = sizeof(struct ethhdr) + sizeof(struct iphdr) +
                     sizeof(struct udphdr) + offsetof(dhcp_t, options);
    if ((size_t)bytes_received < min_len) return;

    struct ethhdr *eth = (struct ethhdr *)rx_buf;
    if (ntohs(eth->h_proto) != ETH_P_IP) return;

    struct iphdr *ip = (struct iphdr *)(rx_buf + sizeof(struct ethhdr));
    size_t ip_hdr_len = (size_t)ip->ihl * 4;
    if (ip->version != 4 || ip->protocol != IPPROTO_UDP) return;

    size_t udp_offset = sizeof(struct ethhdr) + ip_hdr_len;
    if ((size_t)bytes_received < udp_offset + sizeof(struct udphdr) + offsetof(dhcp_t, options)) {
        return;
    }

    struct udphdr *udp = (struct udphdr *)(rx_buf + udp_offset);
    if (ntohs(udp->source) != 67 || ntohs(udp->dest) != 68) return;

    size_t dhcp_offset = udp_offset + sizeof(struct udphdr);
    dhcp_t *dhcp = (dhcp_t *)(rx_buf + dhcp_offset);

    // 3. Verify transaction ID (XID) and client MAC address
    if (dhcp->xid != ctx->xid) return;
    if (memcmp(dhcp->chaddr, ctx->mac, 6) != 0) return;

    size_t opts_offset = dhcp_offset + offsetof(dhcp_t, options);
    size_t opts_len = (size_t)bytes_received - opts_offset;

    parsed_options_t opts;
    parse_dhcp_options(dhcp->options, opts_len, &opts);

    uint64_t now = now_ms();

    if (ctx->state == STATE_SELECTING && opts.msg_type == DHCP_OFFER) {
        PRINT(VERBOSE_LEVEL_INFO, "Received DHCPOFFER (%zd bytes)\n", bytes_received);

        ctx->offered_ip_raw = dhcp->yiaddr;
        ctx->server_ip_raw  = dhcp->siaddr;

        if (opts.has_subnet)  ctx->lease.netmask.s_addr = opts.subnet_mask;
        if (opts.has_gateway) ctx->lease.gateway.s_addr = opts.gateway;
        if (opts.has_dns)     ctx->lease.dns.s_addr     = opts.dns_server;

        char mask_str[INET_ADDRSTRLEN], gw_str[INET_ADDRSTRLEN], dns_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &ctx->lease.netmask, mask_str, INET_ADDRSTRLEN);
        inet_ntop(AF_INET, &ctx->lease.gateway, gw_str, INET_ADDRSTRLEN);
        inet_ntop(AF_INET, &ctx->lease.dns, dns_str, INET_ADDRSTRLEN);

        PRINT(VERBOSE_LEVEL_INFO, "Offer -> Mask: %s | GW: %s | DNS: %s\n",
              mask_str, gw_str, dns_str);

        ctx->retry_count = 0;
        send_request_pkt(ctx, "REQUESTING");
        ctx->state = STATE_REQUESTING;
        ctx->next_timer_ms = now + 2000ULL;

    } else if ((ctx->state == STATE_REQUESTING ||
    ctx->state == STATE_RENEWING   ||
    ctx->state == STATE_REBINDING) && opts.msg_type == DHCP_ACK) {

        PRINT(VERBOSE_LEVEL_INFO, "Received DHCPACK (%zd bytes)\n", bytes_received);

        ctx->offered_ip_raw = dhcp->yiaddr;
        ctx->server_ip_raw  = dhcp->siaddr;

        struct in_addr addr;
        addr.s_addr = htonl(dhcp->yiaddr);

        struct in_addr server_in_addr;
        server_in_addr.s_addr = dhcp->siaddr;

        if (opts.has_subnet)  ctx->lease.netmask.s_addr = opts.subnet_mask;
        if (opts.has_gateway) ctx->lease.gateway.s_addr = opts.gateway;
        if (opts.has_dns)     ctx->lease.dns.s_addr     = opts.dns_server;

        uint32_t lease_time = opts.has_lease_time ? opts.lease_time : 60;

        char ip_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &addr, ip_str, INET_ADDRSTRLEN);
        PRINT(VERBOSE_LEVEL_INFO, "Bound IP: %s | Lease time: %u sec\n", ip_str, lease_time);

        ctx->lease.yiaddr      = addr;
        ctx->lease.server_id   = server_in_addr;
        ctx->lease.acquired_at = time(NULL);
        ctx->lease.lease_time  = lease_time;
        strncpy(ctx->lease.iface, ctx->dev, IFNAMSIZ - 1);
        ctx->lease.iface[IFNAMSIZ - 1] = '\0';

        save_client_config(&ctx->lease, "./lease");
        apply_net_config(ctx->dev, ctx->lease.yiaddr, ctx->lease.netmask, ctx->lease.gateway);

        uint64_t lease_ms = (uint64_t)lease_time * 1000ULL;
        ctx->t1_ms  = now + (lease_ms / 2);          // 50%
        ctx->t2_ms  = now + ((lease_ms * 7) / 8);    // 87.5%
        ctx->exp_ms = now + lease_ms;                // 100%

        ctx->state = STATE_BOUND;
        ctx->next_timer_ms = ctx->t1_ms;

        PRINT(VERBOSE_LEVEL_INFO, "Sleeping until T1 (%u ms)\n", (unsigned)(lease_ms / 2));

    } else if (opts.msg_type == DHCP_NAK) {
        PRINT(VERBOSE_LEVEL_ERROR, "Received DHCPNAK -> clearing IP and restarting DORA\n");
        clear_net_config(ctx->dev);
        ctx->state = STATE_INIT;
        ctx->next_timer_ms = now;
    }
}

int main(int argc, char* argv[]) {

    int result;
    char *dev;
    u_int8_t mac[6];

    if (argc < 2 || (strcmp(argv[1], "-h") == 0)) {
        printf("Usage: %s <interface>\n", argv[0]);
        return 0;
    }

    signal(SIGINT, handle_sigint);
    signal(SIGTERM, handle_sigint);

    dev = argv[1];

    /* Get the MAC address of the interface */
    result = get_mac_address(dev, mac);

    if (result != 0)
    {
        PRINT(VERBOSE_LEVEL_ERROR, "Unable to get MAC address for %s", dev);
        return -1;
    }
    PRINT(VERBOSE_LEVEL_INFO, "%s MAC : %02X:%02X:%02X:%02X:%02X:%02X",
          dev, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);


    dhcp_client_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    strncpy(ctx.dev, dev, IFNAMSIZ - 1);

    // 1. Create a Layer 2 raw socket, AF_PACKET and SOCK_RAW
    ctx.sock = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (ctx.sock < 0) {
        perror("socket failed (run with sudo)");
        return 1;
    }

    // 2. Look up the interface index for veth_client
    unsigned int if_index = if_nametoindex(dev);
    if (if_index == 0) {
        perror("if_nametoindex failed");
        close(ctx.sock);
        return 1;
    }

    PRINT(VERBOSE_LEVEL_INFO, "Interface index is %d\n", if_index);

    // 3. Bind the raw socket exclusively to veth_client
    ctx.sll.sll_family   = AF_PACKET;
    ctx.sll.sll_ifindex  = if_index;
    ctx.sll.sll_protocol = htons(ETH_P_ALL);

    if (bind(ctx.sock, (struct sockaddr *)&ctx.sll, sizeof(ctx.sll)) < 0) {
        perror("bind failed");
        close(ctx.sock);
        return 1;
    }

    ctx.state = STATE_INIT;
    ctx.next_timer_ms = now_ms(); // Trigger initial DHCPDISCOVER immediately

    struct pollfd pfd = {
        .fd = ctx.sock,
        .events = POLLIN
    };

    while(keep_running) {
        uint64_t now = now_ms();
        int timeout_ms = (ctx.next_timer_ms > now)
                         ? (int)(ctx.next_timer_ms - now)
                         : 0;

        int ready = poll(&pfd, 1, timeout_ms);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("poll failed");
            break;
        }

        if (ready > 0 && (pfd.revents & POLLIN)) {
            on_packet(&ctx);
        } else if (ready == 0) {
            on_timeout(&ctx);
        }
    }

    close(ctx.sock);
    return 0;
}
