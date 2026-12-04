#include<stdio.h>
#include<string.h>
#include<stdint.h>
#include<time.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<net/route.h>
#include<sys/ioctl.h>
#include<unistd.h>

struct dhcp_lease{
    char iface[16];
    struct in_addr yiaddr;      // Assigned IP
    struct in_addr netmask;     // Option 1
    struct in_addr gateway;     // Option 3
    struct in_addr dns;         // Option 6
    struct in_addr server_id;   // Option 54 (needed for unicast T1 renewal)
    uint32_t lease_time;        // Option 51 (seconds)
    time_t acquired_at;
};

int save_client_config(const struct dhcp_lease *lease, const char *lease_path);

int apply_net_config(const char *iface, struct in_addr ip, struct in_addr mask, struct in_addr gw);

void clear_net_config(const char *iface);
