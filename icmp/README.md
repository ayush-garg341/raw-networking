## Internet Control Message Protocol (ICMP)
### ICMP Header
The ICMP header starts after bit 160 of the IP header (unless IP options are used).


| Bits | 160-167 | 168-175 | 176-183  | 184-191 |
| :--- | :-----: | :-----: | :------: | :-----: |
| 160  |  Type   |  Code   | Checksum |   ...   |
| 192  |   ID    |   ...   | Sequence |   ...   |

- **Type** - ICMP type.
- **Code** - Subtype to the given ICMP type.
- **Checksum** - Error checking data calculated from the ICMP header + data, with value 0 for this
field.
- **ID** - An ID value, should be returned in the case of echo reply.
- **Sequence** - A sequence value, should be returned in the case of echo reply.

### Echo Request
The echo request is an ICMP message whose data is expected to be received back in an echo reply
("pong"). The host must respond to all echo requests with an echo reply containing the exact data received
in the request message.
- Type must be set to 8.
- Code must be set to 0.
- The Identifier and Sequence Number can be used by the client to match the reply with the request
that caused the reply. In practice, most Linux systems use a unique identifier for every ping
process, and sequence number is an increasing number within that process. Windows uses a fixed
identifier, which varies between Windows versions, and a sequence number that is only reset at
boot time.
- The data received by the echo request must be entirely included in the echo reply.

### Echo Reply
The echo reply is an ICMP message generated in response to an echo request, and is mandatory for all
hosts and routers.
- Type and code must be set to 0.
- The identifier and sequence number can be used by the client to determine which echo requests
are associated with the echo replies.
- The data received in the echo request must be entirely included in the echo reply.
