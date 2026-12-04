### What we are building?
- DHCP server
    - Listens UDP, IPv4 on port 67
- DHCP client
    - Sends UDP, IPv4 from port 68
    - [ Ethernet Header (14B) (Link layer ) ] -> [ IPv4 Header (20B) (Network Layer) ] -> [ UDP Header (8B) (Transport Layer)] -> [ DHCP Payload (240B+) (Application Layer) ]


### How to test the client-server model on linux??
- We can not test like normal application because the DHCP client will be running on linux host and sending the DHCP request to router.
- To force it to send its request to our custom DHCP server, we have to use another custom networking namespace.
- And use the namespace to operate the client and server.
- Create an isolated namespace for the client:
```bash
sudo ip netns add dhcp_client_ns
```
- Create a virtual cable (veth0 ↔ veth1) connecting your host to the namespace:
```bash
sudo ip link add veth_server type veth peer name veth_client
sudo ip link set veth_client netns dhcp_client_ns
```
- Configure your server's interface on the main host:
```bash
sudo ip addr add 192.168.50.1/24 dev veth_server
sudo ip link set veth_server up
```
- Bring up the client interface inside the namespace (with no IP):
```bash
sudo ip netns exec dhcp_client_ns ip link set lo up
sudo ip netns exec dhcp_client_ns ip link set veth_client up
```

- Compile the client and server
```
gcc dhcp/client.c dhcp/processlease.c -o client
gcc dhcp/server.c dhcp/lease.c -o server
```

- Launch Your Host-Compiled Client Inside dhcp_client_ns
```bash
sudo ip netns exec dhcp_client_ns ./your_dhcp_client <ifname>
```


- All these operations will happen inside custom networking namespace `dhcp_client_ns`
- Bind the client socket to use `veth_client` and server socket to use `veth_server` and all the communication will take place between client and server. As `veth_server` and `veth_client` are wired as two ends of a cable.

### Seeing the correct data in veth_server after disabling rp filter and enabling iptable input port 67. I am confused, what is rp filter?? ANd why we needed to enable ip table port.
- Both rp_filter and iptables are built-in Linux security defenses designed to protect normal servers from malicious traffic—and both happen to treat a raw DHCPDISCOVER packet (0.0.0.0 → 255.255.255.255) as suspicious by default.
- What is `rp_filter` (Reverse path filtering)?
    - `rp_filter` is an anti-spoofing security feature inside the Linux kernel. Its job is to verify that every incoming packet has a legitimate, routable Source IP address.
    - **How it normally works**: When a packet arrives on veth_server, the kernel looks at its Source IP and asks its own routing table: "If I wanted to send a reply back to this Source IP, would I send it out through veth_server?" If the answer is "no" (or "I don't have a valid route for that IP"), the kernel assumes a hacker is forging fake Source IPs and silently drops the packet before any C program sees it.
    - **Why it blocked your DHCP packet**: Your client's DHCPDISCOVER packet has a Source IP of 0.0.0.0 (because it has no IP yet). Because veth_server is configured for 192.168.50.0/24 and 0.0.0.0 is an unroutable placeholder address, rp_filter flagged your packet as a spoofed source and threw it away.
    - **What rp_filter=0 did**: Setting it to 0 told the kernel: *"Trust all packets arriving on veth_server even if their Source IP (0.0.0.0) isn't in my routing table yet."*
    ```bash
    sudo sysctl -w net.ipv4.conf.all.rp_filter=0
    sudo sysctl -w net.ipv4.conf.veth_server.rp_filter=0
    ```

- Why We Needed the iptables Port 67 Rule?
    - `iptables` (or `nftables` / `ufw`) is the Linux host firewall. Even after `rp_filter` lets a packet pass the routing check, the firewall inspects every packet before handing it to a user-space socket (`recvfrom()`).
    - **Why it was blocked on your machine**: Remember from your ss output earlier that you have virbr0 (dnsmasq) running on your system (used by KVM/QEMU/libvirt virtual machines). When libvirt sets up virbr0, it often configures strict default firewall rules on the host's INPUT chain so random untrusted interfaces cannot send DHCP requests (UDP port 67) to your host machine.
    - **Why tcpdump saw it anyway**: tcpdump taps into the network card driver at Layer 2 before the packet reaches rp_filter or iptables. That is why tcpdump showed your packet arriving safely while your C program never received it.
    - **What the iptables command did**: Adding -I INPUT 1 -i veth_server -p udp --dport 67 -j ACCEPT placed a rule at the very top (#1) of the firewall's incoming checklist saying: *"Allow UDP traffic on port 67 arriving from veth_server to reach my C program."*
    ```bash
    sudo iptables -I INPUT 1 -i veth_server -p udp --dport 67 -j ACCEPT
    ```

Summary of the Packet's Journey Through Linux

1. **Network Card (veth_server)**: Receives raw frame → tcpdump sees it here.
2. **Routing Check (rp_filter)**: Checks if Src IP 0.0.0.0 is valid → Previously dropped here.
3. **Host Firewall (iptables INPUT)**: Checks if UDP port 67 is allowed on veth_server → Previously dropped here.
4. **Your C Socket (recvfrom)**: Delivers the DHCP payload to your while(1) loop → Working now.


### DHCP offer steps performed by DHCP server.
- The 5-Step IP Selection Priority (RFC 2131)
    - When your C DHCP server receives a DHCPDISCOVER from a client MAC (chaddr), it checks these conditions in exact order:
    - **Static Reservations (MAC-to-IP Pinning)**: First, check if the client's MAC address (chaddr) has a hardcoded static reservation in your configuration (for example, AA:BB:CC:11:22:33 always gets 192.168.50.10). If found, offer that IP immediately.
    - **Existing Active or Expired Lease for This MAC**: Search your lease table for chaddr. If this device already holds an active lease—or had an expired lease whose IP hasn't been given to anyone else yet—offer the exact same IP so the device keeps a stable address.
    - **Client's Requested IP (Option 50)**: Check if the client included Option 50 (Requested IP Address) inside its DHCPDISCOVER (clients do this when rebooting to ask for their old IP back). If that IP is inside your pool and currently FREE, offer it.
    - **First Available FREE IP in the Pool**: Scan your configured IP range (e.g., 192.168.50.100 to 192.168.50.200) for the first address marked FREE.
    - **Reclaim the Oldest Expired Lease**: If every IP in the pool has been used at least once, reclaim the IP whose expires_at timestamp is in the past (current_time > expires_at) and assign it to the new client. *(If all IPs are actively bound and unexpired, the pool is exhausted and the server drops the request.)*

- Conflict Detection Before Offering
    - Before putting the chosen IP into `yiaddr` of the DHCPOFFER, production DHCP servers perform a quick conflict check:
        - Ping / ARP Probe: The server sends an ARP request or ICMP Echo (Ping) to the candidate IP.
        - Why: If someone manually configured a static IP (like `192.168.50.100`) on a device without telling the DHCP server, the probe gets a reply. Your server marks that IP as `CONFLICT / ABANDONED` and moves on to `192.168.50.101`.

### What should be the IP header destination addr in case of DHCP offer, I guess it should be the broad cast reply, right?
- Yes, for your setup, the IP header destination address for a DHCPOFFER should be 255.255.255.255 (Limited Broadcast) on UDP port 68.
- **The Client Has No IP Yet**: At the DHCPOFFER stage, the client's network interface is still unconfigured (0.0.0.0). If your server sends a standard UDP packet addressed to the newly offered IP (192.168.50.100), the Linux kernel will try to send an ARP request asking "Who has 192.168.50.100?". Because the client has not assigned that IP yet, it ignores the ARP request and the packet never leaves your server.
- **The Broadcast Flag (0x8000)**: Earlier, we set `dhcp->flags = htons(0x8000)` in your client's DHCPDISCOVER. According to RFC 2131, whenever this broadcast bit is set, the DHCP server must send its DHCPOFFER and DHCPACK to 255.255.255.255:68.

### Umm do not I need to complete packet: Eth + IP + UDP + DHCP from DHCP server ??
- No, on the server side you do NOT build Eth + IP + UDP headers manually—you only pass the struct dhcp_packet directly to sendto().
- Why Your Client Needed All 4 Headers, While Your Server Only Needs 1
    - Your DHCP Client
        - AF_PACKET sits at Layer 2 (just like libpcap does under the hood), so you build all 4 headers on sendto(), and when recvfrom() captures the server's DHCPOFFER, you receive all 4 headers back and skip the first 42 bytes (14 + 20 + 8) to read struct dhcp_packet.
    - Your DHCP server
        - Because SOCK_DGRAM is a Layer 4 socket, the Linux kernel automatically wraps your struct dhcp_packet inside UDP (port 67 → 68), IP (192.168.50.1 → 255.255.255.255), and Ethernet headers.

    - `AF_PACKET (SOCK_RAW) = You handle all 4 layers (Eth + IP + UDP + DHCP).`
    - `AF_INET (SOCK_DGRAM) = You handle only 1 layer (DHCP payload); the kernel handles the rest.`

### Why do I need the below part in server in sendto??
```c

// Target 255.255.255.255:68 (DHCP Client Port)
struct sockaddr_in broadcast_addr;
memset(&broadcast_addr, 0, sizeof(broadcast_addr));
broadcast_addr.sin_family      = AF_INET;
broadcast_addr.sin_port        = htons(68);
broadcast_addr.sin_addr.s_addr = inet_addr("255.255.255.255");

```
- You need that struct sockaddr_in broadcast_addr block because UDP (SOCK_DGRAM) is connectionless—unlike TCP, your server socket does not remember who it is talking to, so you must explicitly tell the Linux kernel which destination IP address and UDP port to stamp onto every outgoing packet.
- When you pass &broadcast_addr into sendto(), the kernel uses those three fields to build the outer IPv4 and UDP headers around your struct dhcp_packet:
    - `broadcast_addr.sin_family = AF_INET`; Tells the kernel to build a standard IPv4 header around your data.
    - `broadcast_addr.sin_port = htons(68);` Sets the Destination UDP Port to 68 (the standard port where all DHCP clients listen for server replies). htons() converts 68 into Big-Endian network byte order.
    - `broadcast_addr.sin_addr.s_addr = inet_addr("255.255.255.255")`: Sets the Destination IPv4 Address to 255.255.255.255 (Limited Broadcast).

- Why You Can't Just Reuse client_addr from recvfrom()?
    - In a normal UDP echo server, you usually pass the client_addr struct filled by recvfrom() straight back into sendto(). For DHCP, that breaks completely:
    1. **Client Had No IP Yet**: When recvfrom() captured the DHCPDISCOVER, the client's Source IP was 0.0.0.0. If you passed client_addr back to sendto(), the kernel would try to send your DHCPOFFER to 0.0.0.0, which fails immediately.
    2. **Client Might Have Used an Ephemeral Source Port**: If your custom raw client sent DHCPDISCOVER from a random source port instead of port 68, reusing client_addr would send the reply to the wrong port. Setting htons(68) guarantees the reply always lands on the official DHCP client port (68).

### But where is the client mac's address so that if multiple clients are listening, then correct client receives this??
- When broadcasting a DHCPOFFER to 255.255.255.255:68, every client on the local network receives the packet at the hardware level, and each client filters it in software by checking two fields inside your struct dhcp_packet payload: chaddr (Client MAC Address) and xid (Transaction ID).
- What If You Want Unicast Delivery to Only One MAC?
    - If a client sends DHCPDISCOVER without the Broadcast flag (flags == 0x0000), a production server avoids broadcasting to everyone by opening a raw AF_PACKET socket and setting:
        - **Ethernet Destination MAC (eth->h_dest)**: discover->chaddr (the specific client's MAC address, instead of FF:FF:FF:FF:FF:FF).
        - **IPv4 Destination IP (ip->daddr)**: offered_ip (yiaddr).

### Debug anything via gdb
- how do I attach gdb to the client process and debug the things by setting the breakpoint?
- Compile with Debug Symbols
    - `gcc -g -O0 dhcp_client.c -o dhcp_client`
- Find the Process ID (PID) and Attach GDB
    - pgrep dhcp_client
    - sudo gdb -p <PID>
- Or if client is not long running program:
    - `sudo ip netns exec dhcp_client_ns gdb --args ./client veth_client`
- Then use normal gdb commands:
    - break parse_dhcp_offer # Break at a function name
    - break dhcp_client.c:85 # Or break at a specific file and line number
    - continue # Resume the process so it waits for incoming packets
- Check parsed struct values:
    - (gdb) print *eth
    - (gdb) print *ip
    - (gdb) print *udp
    - (gdb) print *dhcp
- Dump the first 64 bytes of buffer in hex
    - (gdb) x/64bx buffer
- Other useful commands to check the individual values
    - p ntohs($5.uh_sport)
    - p ntohs($5.uh_dport)
    - p ntohs($5.uh_ulen)
- Conver the address into readable form
    - Use `inet_ntoa` in GDB:
        - `p (char *)inet_ntoa(dhcp->yiaddr)` or `p (char *)inet_ntoa(*(struct in_addr *)&dhcp->yiaddr)`


### How to store the network details in file??
- In Linux, you should always write configuration files to a temporary path first and call `rename()`. Because `rename()` is atomic at the filesystem level, any running process reading `/etc/resolv.conf` will never see a half-written or empty file during a lease renewal.

### Are These Details (like ip addr, dns addr, gateway addr, subnet mask) Linux Namespace Specific?
- Only half of them are. In Linux, network state and filesystem state belong to two completely separate kernel namespaces:
    - **Network Namespace (netns)** — Isolated: Interface IP addresses, subnet masks, routing tables, ARP caches, and raw/UDP sockets are 100% isolated inside the network namespace. Assigning 192.168.1.50/24 and a default gateway inside client_ns will never affect your host or other namespaces.
    - **Mount Namespace (mnt)** — Shared by default: Files on disk (/etc/resolv.conf, /var/lib/...) are governed by the mount namespace, not the network namespace. If you run sudo ip netns exec client_ns ./dhcp_client directly on Ubuntu without Docker, your client will overwrite your host's /etc/resolv.conf, and multiple client namespaces writing to a hardcoded /tmp/dhcp.lease will overwrite each other.

### How to test real internet connectivity from inside an isolated netns??
- Two things must happen after DORA
    - Your C client must push the received IP, netmask, and gateway into the namespace's kernel stack (not just write them to a file)
    - Your host machine must forward and NAT traffic from that namespace out to your real internet interface.
- Writing these files (lease and resolve.conf) only saves state and DNS—to actually make packets route in the kernel, your client still needs to apply yiaddr/netmask and gateway to the interface via ioctl() (SIOCSIFADDR, SIOCSIFNETMASK, SIOCADDRT) or NETLINK_ROUTE sockets.

### How /etc/resolv.conf Works with Linux Namespaces?
- Network namespaces vs mount namespaces.
- Linux isolates different system resources using separate namespace types:
    - **Network Namespace (netns)**: Isolates network interfaces (veth_client), IP addresses, routing tables, ARP caches, and sockets. It does not isolate files on disk.
    - **Mount Namespace (mnt)**: Isolates filesystem mount points (which file or directory appears at a given path).
- Because /etc/resolv.conf is a regular file path on disk, creating a network namespace alone does not give that namespace its own DNS configuration. Without filesystem isolation, any process inside dhcp_client_ns that reads or writes /etc/resolv.conf accesses the host's /etc/resolv.conf.
- What the Host's Original /etc/resolv.conf Is:
    - On Ubuntu, /etc/resolv.conf is not a plain text file—it is a symbolic link managed by systemd-resolved:
    ```
    /etc/resolv.conf  ──(symlink)──▶  ../run/systemd/resolve/stub-resolv.conf
    ```
    - Inside that target file is nameserver 127.0.0.53, which tells all normal host applications to send DNS queries to Ubuntu's local stub resolver daemon (systemd-resolved).
- How /etc/netns/<name>/resolv.conf Binds Inside netns (Without Affecting the Host)
    - The `iproute2` tool (ip netns exec) has a built-in convention to isolate /etc/resolv.conf per network namespace without modifying your host's DNS setup:
        - You create a staging file on the host:
            ```bash
            sudo mkdir -p /etc/netns/dhcp_client_ns
            sudo touch /etc/netns/dhcp_client_ns/resolv.conf
            ```

            - On the host, /etc/netns/dhcp_client_ns/resolv.conf is just an ordinary file sitting in a subfolder. It is not linked or bound to the host's /etc/resolv.conf, so the host continues using 127.0.0.53 untouched.
        - `ip netns exec` creates a private Mount Namespace: Every time you run `sudo ip netns exec dhcp_client_ns <command>`, the ip utility calls `unshare(CLONE_NEWNS)` to give that command its own private view of the filesystem mount table.
        - ip performs a single-file Bind Mount inside that private view: ip checks if /etc/netns/dhcp_client_ns/resolv.conf exists. Because it does, ip runs the equivalent of:
            ```bash
            mount --bind /etc/netns/dhcp_client_ns/resolv.conf /etc/resolv.conf
            ```
            - A bind mount is a kernel Virtual File System (VFS) mapping that attaches an existing file's underlying disk inode onto another path. Inside dhcp_client_ns's temporary mount namespace, /etc/netns/dhcp_client_ns/resolv.conf is laid directly on top of /etc/resolv.conf, covering up the host's symlink.
    - Why we keep `/etc/resolv.conf` in C code: Your C DHCP client writes to /etc/resolv.conf (not /etc/netns/...). Inside ip netns exec, the kernel redirects that write through the bind mount into Inode #9912 (/etc/netns/dhcp_client_ns/resolv.conf), so the DNS config persists on disk even after the command exits. This also keeps your C binary portable to Docker containers and bare-metal Linux.
    - Why the host was overwritten earlier: If /etc/netns/dhcp_client_ns/resolv.conf does not exist yet (or is misspelled resolve.conf with an e), ip netns exec skips the bind mount, so /etc/resolv.conf inside the namespace still points to the host's /etc/resolv.conf.

- The rename() vs. fopen(..., "w") (EBUSY) Trap in C
    - In standard Linux programming, config files are updated atomically by writing to /etc/resolv.conf.tmp and calling rename("/etc/resolv.conf.tmp", "/etc/resolv.conf"). Inside ip netns exec, this fails:
        - Because /etc/resolv.conf is an **active** single-file mount point, the Linux kernel forbids rename() from unlinking and replacing it, returning errno = EBUSY ("Device or resource busy").
        - When rename() fails silently, the DNS text stays stranded in /etc/resolv.conf.tmp, leaving /etc/netns/dhcp_client_ns/resolv.conf empty (0 bytes).
        - The Fix: Open /etc/resolv.conf directly with fopen("/etc/resolv.conf", "w"). Opening in "w" mode truncates and writes data straight through the bind mount into the existing underlying inode without attempting to replace the mount point itself.

### Kernel Routing, IP Forwarding, NAT, and Masquerading
- Writing Files vs. Configuring the Kernel
- Saving ip=192.168.50.2, gateway=192.168.50.1, and dns=8.8.8.8 into a .lease file only records state on disk. For the kernel inside dhcp_client_ns to actually transmit packets, your C client must configure the network stack via ioctl() in strict order:
    - SIOCSIFADDR: Assign 192.168.50.2 to veth_client.
    - SIOCSIFNETMASK: Assign 255.255.255.0 (/24).
    - SIOCSIFFLAGS (IFF_UP | IFF_RUNNING): Bring the link up. This causes the kernel to automatically insert the connected subnet route (192.168.50.0/24 ... scope link).
    - SIOCADDRT: Install the default gateway (0.0.0.0/0 via 192.168.50.1). This must happen after step 3; otherwise the kernel does not know 192.168.50.1 is reachable on-link and rejects the route with ENETUNREACH. (Also ensure sin_family = AF_INET is set on rt_dst, rt_genmask, and rt_gateway, and do not call htonl() on in_addr values already parsed in network byte order from the DHCP packet).

- How the Two Routing Table Entries Work
    - Once configured, ip route show inside dhcp_client_ns displays two routes:
        ```bash
        default via 192.168.50.1 dev veth_client
        192.168.50.0/24 dev veth_client proto kernel scope link src 192.168.50.2
        ```
        - 192.168.50.0/24 ... scope link (Local Subnet Route): Matches any destination IP in 192.168.50.0/24. By Longest Prefix Match, /24 takes priority over default (/0). scope link means the destination sits directly on the local Layer 2 wire with no router in between, so the kernel sends an ARP request for the destination IP itself (e.g., 192.168.50.1). src 192.168.50.2 sets the default source IP on outbound packets.
        - default via 192.168.50.1 dev veth_client (0.0.0.0/0 Fallback Route): Matches any destination outside 192.168.50.0/24 (such as 8.8.8.8). Instead of ARPing for 8.8.8.8, the kernel ARPs for the next-hop gateway's MAC (192.168.50.1) and transmits the frame out veth_client. (If this line is missing, ping 8.8.8.8 immediately fails locally with Network is unreachable.)

- End-to-End Packet Journey & Why Both Forwarding and NAT Are Needed
    - In your setup, veth_client sits inside dhcp_client_ns while its peer veth_server (192.168.50.1/24) sits in the host's root namespace. Every frame leaving veth_client physically arrives on veth_server on the host.
    - Pinging 192.168.50.1: Succeeds without forwarding or NAT because 192.168.50.1 is a local IP owned by the host itself.
    - Pinging 8.8.8.8: Hits two separate walls on the host unless both are configured:
        - Wall 1: IP Forwarding (net.ipv4.ip_forward = 1)
            - When a packet arrives on veth_server with Dst IP = 8.8.8.8, the host sees that 8.8.8.8 does not belong to any local host interface—it must be routed from veth_server out through the host's internet NIC (wlp2s0/eth0).
            - Linux defaults to net.ipv4.ip_forward = 0 so regular computers do not act as routers, causing the host kernel to immediately drop the packet.
            - Additionally, if Docker is installed on Ubuntu, Docker sets the iptables FORWARD chain default policy to DROP, so explicit ACCEPT rules are needed to allow packets between veth_server and your outbound NIC.
        - Wall 2: NAT and Masquerading ( iptables -t nat -A POSTROUTING ... -j MASQUERADE )
            - Even with ip_forward = 1, the host forwards the packet out your Wi-Fi/Ethernet card with its original header (Src IP = 192.168.50.2, Dst IP = 8.8.8.8). This breaks the return path for two reasons:
            - 192.168.50.2 is a private, unroutable IP address on the public internet.
            - Your home router only knows its own LAN subnet (e.g., 192.168.29.0/24). When 8.8.8.8 replies, your home router has no route telling it that 192.168.50.0/24 lives behind your Ubuntu laptop (192.168.29.15), so it drops the reply.
            - What MASQUERADE (Dynamic Source NAT) does: In the POSTROUTING hook—right before the packet leaves your host's outbound NIC—the kernel rewrites the Source IP from 192.168.50.2 to your host's own LAN IP (192.168.29.15) and records the translation in its connection-tracking (conntrack) table.
            - (MASQUERADE is a specialized form of Source NAT (SNAT) that automatically looks up the outbound interface's current IP address rather than hardcoding a static IP, making it ideal for laptops whose Wi-Fi IP may change.)

- Enable IP forwarding and NAT on the host.
```bash
OUT_IF=$(ip route show default | awk '{print $5; exit}')

sudo sysctl -w net.ipv4.ip_forward=1
sudo iptables -t nat -A POSTROUTING -s 192.168.50.0/24 -o "$OUT_IF" -j MASQUERADE
sudo iptables -A FORWARD -i veth_server -o "$OUT_IF" -j ACCEPT
sudo iptables -A FORWARD -i "$OUT_IF" -o veth_server -m state --state RELATED,ESTABLISHED -j ACCEPT
```

### How poll is helping here to create FSM code?? How state machines are interacting?? How it is created??
- `poll()` does not create the Finite State Machine (FSM). Instead, your code is split into two completely separate jobs:
    - The FSM is the brain: Just an enum variable (ctx.state) plus switch/if rules that say "If I am in State X and Event Y happens, do Action Z and change ctx.state to State W."
    - poll() is the doorbell: A dumb loop that sleeps until one of two external events happens (a packet arrives or a timer expires) and hands that event to the brain.
- poll() returns an int indicating how many file descriptors in your pollfd array are ready or have an event/error (> 0), 0 if the timeout expired before anything was ready, or -1 if an error occurred (setting errno).
    - The return value tells you how many descriptors have activity, not which ones or what happened. 
- The Mental Shift: Linear Code vs. FSM
    - In your original linear code, the line number where the CPU was paused was your state:
        - Paused at the first recvfrom() meant "I am waiting for DHCPOFFER."
        - Paused at the second recvfrom() meant "I am waiting for DHCPACK."
    - That breaks as soon as you add timers or packet loss, because recvfrom() can only wait for a packet—it cannot simultaneously wake up at T1, retry a dropped DISCOVER, or ignore a stray ARP frame without freezing.
    - In an FSM, you move "where am I?" out of the line number and into a variable (ctx.state). Every function does one tiny piece of work and immediately returns to poll().
- How an FSM Is Built in C?
    - There is no special C syntax for an FSM. You build one with three pieces:
        - A state variable (ctx.state): Remembers where you left off across loop iterations (STATE_INIT, STATE_SELECTING, STATE_REQUESTING, STATE_BOUND, STATE_RENEWING, STATE_REBINDING).
        - Two event handlers:
            - on_timeout(&ctx) — runs whenever poll() returns 0 (deadline reached).
            - on_packet(&ctx) — runs whenever poll() returns 1 (frame arrived on veth_client).
        - State checks inside each handler: Each handler inspects ctx.state to decide what the event means right now and overwrites ctx.state to the next state before returning.
- Notice why the exact same poll() call handles every phase of DHCP:
    - When ctx.state is SELECTING, a timeout (ready == 0) means "No offer arrived, resend DISCOVER."
    - When ctx.state is BOUND, the exact same timeout (ready == 0) means "T1 fired, start renewing."
    - When ctx.state is REBINDING, a timeout past exp_ms means "Lease died, strip the IP and reset to INIT."
    - poll() only answers when to wake up. ctx.state tells your code what to do once it wakes up.

![This is a state diagram.](poll.png "This is a sample image.")
