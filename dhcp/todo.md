- Save the details ( configuration details ) in config file /etc/resolv.conf on client side. -> Done
- Check the internet connectivity after saving wrong details.. -> Done

- Build multi-threaded server to handle concurrent clients
- Use the appropriate lock primitives while handling IPs in concurrent env
- Add lease expiration checking code in dhcp client side, so that it renews with dhcp server.
- Handle client disconnect or switch off wifi from client on server side
- Give this code to gemini and ask for security loop hole or if someone could take over the system where this is running.
