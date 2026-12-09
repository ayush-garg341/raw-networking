from __future__ import annotations

from socket import *
import os
import sys
import struct
import time
import select
import binascii

ICMP_ECHO_REQUEST = 8


def checksum(string):
    csum = 0
    countTo = (len(string) // 2) * 2
    count = 0
    while count < countTo:
        thisVal = ord(string[count + 1]) * 256 + ord(string[count])
        csum = csum + thisVal
        csum = csum & 0xFFFFFFFF
        count = count + 2
    if countTo < len(string):
        csum = csum + ord(string[len(string) - 1])
        csum = csum & 0xFFFFFFFF
    csum = (csum >> 16) + (csum & 0xFFFF)
    csum = csum + (csum >> 16)
    answer = ~csum
    answer = answer & 0xFFFF
    answer = answer >> 8 | (answer << 8 & 0xFF00)
    return answer


def receiveOnePing(mySocket, ID, timeout, destAddr, sequence_number) -> tuple[str, int]:
    timeLeft = timeout
    rtt_ms = -1
    while 1:
        startedSelect = time.time()

        # waits for incoming data on mySocket up to a maximum duration (timeLeft) while
        # measuring how long it actually waited.
        whatReady = select.select([mySocket], [], [], timeLeft)
        howLongInSelect = time.time() - startedSelect
        if whatReady[0] == []:  # Timeout
            return ("Request timed out during select", rtt_ms)
        timeReceived = time.time()
        recPacket, addr = mySocket.recvfrom(1024)

        # Fill in start

        # 1. Dynamically find the IP header length (IHL) in case IP options exist
        # The lower 4 bits of the first byte store the length in 32-bit (4-byte) words
        ip_header_len = (recPacket[0] & 0x0F) * 4

        # 2. Slice past the IP header to read the 8-byte ICMP header
        icmp_header = recPacket[ip_header_len : ip_header_len + 8]
        icmp_type, code, checksum, reply_id, reply_seq = struct.unpack(
            "BBHHH", icmp_header
        )
        if (
            reply_id == ID
            and sequence_number == reply_seq
            and addr[0] == destAddr
            and icmp_type == 0
            and code == 0
        ):

            # 2. Extract the ICMP data (everything after the 8-byte header,
            # total is 56 bytes but usable only starting 8 bytes)
            icmp_data = recPacket[ip_header_len + 8 :]

            # 3. If you packed an 8-byte double (timestamp) as the payload
            time_sent = struct.unpack("d", icmp_data[:8])[0]
            rtt_ms = (timeReceived - time_sent) * 1000

            ttl = recPacket[8]
            print(
                f"64 bytes from {addr[0]}: icmp_seq={sequence_number} ttl={ttl} time={rtt_ms}"
            )

        elif icmp_type == 3:
            print("icmp type 3")
            if code == 0:
                return ("Destination Network Unreachable", rtt_ms)
            elif code == 1:
                return ("Destination Host Unreachable", rtt_ms)
        # Fill in end
        timeLeft = timeLeft - howLongInSelect
        if timeLeft <= 0:
            return ("Request timed out.", rtt_ms)

    return ("", rtt_ms)


def sendOnePing(mySocket, destAddr, ID, sequence_number):
    # Header is type (8), code (8), checksum (16), id (16), sequence (16)
    myChecksum = 0
    # Make a dummy header with a 0 checksum
    # struct -- Interpret strings as packed binary data
    header = struct.pack("bbHHh", ICMP_ECHO_REQUEST, 0, myChecksum, ID, sequence_number)
    data = struct.pack("d", time.time())
    # Calculate the checksum on the data and the dummy header.
    myChecksum = checksum(str(header + data))

    # Get the right checksum, and put in the header
    if sys.platform == "darwin":
        # Convert 16-bit integers from host to network byte order
        myChecksum = htons(myChecksum) & 0xFFFF
    else:
        myChecksum = htons(myChecksum)
    header = struct.pack("bbHHh", ICMP_ECHO_REQUEST, 0, myChecksum, ID, sequence_number)
    packet = header + data
    mySocket.sendto(packet, (destAddr, 1))  # AF_INET address must be tuple, not str
    # Both LISTS and TUPLES consist of a number of objects
    # which can be referenced by their position number within the object.


def doOnePing(destAddr, timeout, sequence_number):
    icmp = getprotobyname("icmp")
    # SOCK_RAW is a powerful socket type. For more details: http://sock-raw.org/papers/sock_raw
    mySocket = socket(AF_INET, SOCK_RAW, icmp)
    myID = os.getpid() & 0xFFFF  # Return the current process i
    sendOnePing(mySocket, destAddr, myID, sequence_number)
    delay = receiveOnePing(mySocket, myID, timeout, destAddr, sequence_number)
    mySocket.close()
    return delay


def ping(host, timeout=1):
    # timeout=1 means: If one second goes by without a reply from the server,
    # the client assumes that either the client's ping or the server's pong is lost
    dest = gethostbyname(host)
    print("Pinging " + dest + " using Python: " + "56 data bytes")
    print("")
    # Send ping requests to a server separated by approximately one second

    min_rtt = max_rtt = None
    total_rtt = 0
    failed = 0
    total_sent = 0

    sequence_number = 1
    start = time.time()
    try:
        while 1:
            total_sent += 1
            delay = doOnePing(dest, timeout, sequence_number)
            # print("delay: ", delay)
            msg, rtt = delay
            if (
                msg == "Destination Network Unreachable"
                or msg == "Destination Host Unreachable"
            ) and rtt == -1:
                print(msg)
                break
            if rtt != -1:
                if min_rtt is None:
                    min_rtt = rtt
                    max_rtt = rtt
                min_rtt = min(min_rtt, rtt)
                max_rtt = max(max_rtt, rtt)
                total_rtt += rtt
            else:
                failed += 1

            time.sleep(1)  # one second
            sequence_number += 1
    except KeyboardInterrupt:
        failed_pct = (failed / total_sent) * 100
        if total_sent == failed:
            print(
                f"{total_sent} packets transmitted, 0 received, 100% packet loss, time {(time.time() - start)*1000}ms"
            )
        else:
            print(
                f"{total_sent} packets transmitted, {total_sent - failed} packets received, {failed_pct}% packet loss"
            )
            avg_rtt = total_rtt / (total_sent - failed)
            print(f"round-trip min/avg/max = {min_rtt}/{avg_rtt}/{max_rtt} ms")


if __name__ == "__main__":
    print(sys.argv)
    if len(sys.argv) != 2:
        print("Usage: sudo python3 pinger.py <hostname>")
        exit(0)
    hostname = sys.argv[1]
    ping(hostname)
