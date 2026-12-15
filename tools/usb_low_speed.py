"""Local usbredir peer for a synthetic low-speed boot keyboard in QEMU."""

from contextlib import contextmanager
import socket
import struct
import time


# Packet types from usbredirproto.h. Negotiate 32-bit packet IDs, device
# version and endpoint maximum packet size. No physical USB device is opened.
HELLO, CONNECT, RESET, INTERFACES, ENDPOINTS = 0, 1, 3, 4, 5
SET_CONFIG, GET_CONFIG, CONFIG_STATUS = 6, 7, 8
START_IN, STOP_IN, IN_STATUS = 15, 16, 17
CONTROL, INTERRUPT = 100, 103
HEADER = struct.Struct("<III")
SETUP = struct.Struct("<BBBBHHH")
REPORT = bytes.fromhex(
    "05 01 09 06 a1 01 05 07 19 e0 29 e7 15 00 25 01 75 01 95 08 81 02 "
    "95 01 75 08 81 01 95 05 75 01 05 08 19 01 29 05 91 02 95 01 75 03 "
    "91 01 95 06 75 08 15 00 25 65 05 07 19 00 29 65 81 00 c0")
DESCRIPTORS = {
    0x0100: bytes.fromhex("12 01 10 01 00 00 00 08 ab 20 12 00 00 01 00 00 00 01"),
    0x0200: (bytes.fromhex("09 02 22 00 01 01 00 80 19 09 04 00 00 01 03 01 01 00 "
                           "09 21 11 01 00 01 22") + struct.pack("<H", len(REPORT)) +
             bytes.fromhex("07 05 81 03 08 00 0a")),
    0x2200: REPORT,
}


@contextmanager
def keyboard(path, timeout):
    """Keep the virtual device connected until the guest consumes its reports."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
        peer.settimeout(timeout)
        peer.connect(str(path))

        def send(kind, data, serial=0):
            peer.sendall(HEADER.pack(kind, len(data), serial) + data)

        def receive(size):
            data = b""
            while len(data) < size:
                chunk = peer.recv(size - len(data))
                if not chunk:
                    raise RuntimeError("short usbredir packet")
                data += chunk
            return data

        send(HELLO, struct.pack("<64sI", b"AkaOS low-speed HID", (1 << 1) | (1 << 4)))
        configured = 0
        listening = num_lock = False
        deadline = time.monotonic() + timeout
        while not (listening and num_lock and configured == 1):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise RuntimeError("low-speed keyboard did not finish enumeration")
            peer.settimeout(remaining)
            kind, size, serial = HEADER.unpack(receive(HEADER.size))
            if size > 4096:
                raise RuntimeError("unexpected usbredir packet length")
            data = receive(size)
            if kind == HELLO:
                send(INTERFACES, struct.pack("<I32s32s32s32s", 1, b"", b"\x03", b"\x01", b"\x01"))
                types, intervals, sizes = [255] * 32, [0] * 32, [0] * 32
                types[0] = types[16] = 0  # EP0 OUT and IN
                types[17], intervals[17] = 3, 10  # EP1 IN, interrupt, 10 ms
                sizes[0] = sizes[16] = sizes[17] = 8
                send(ENDPOINTS, bytes(types + intervals + [0] * 32) + struct.pack("<32H", *sizes))
                send(CONNECT, struct.pack("<4B3H", 0, 0, 0, 0, 0x20ab, 0x12, 0x100))
            elif kind == RESET:
                configured = 0
                listening = num_lock = False
            elif kind in (SET_CONFIG, GET_CONFIG):
                if kind == SET_CONFIG:
                    configured = data[0]
                send(CONFIG_STATUS, bytes([0, configured]), serial)
            elif kind in (START_IN, STOP_IN):
                if data != b"\x81":
                    raise RuntimeError("incorrect low-speed interrupt endpoint")
                send(IN_STATUS, bytes([0, data[0]]), serial)
                listening = kind == START_IN
            elif kind == CONTROL:
                ep, request, mode, _, value, index, length = SETUP.unpack_from(data)
                status, payload = 0, b""
                if request == 6 and value in DESCRIPTORS:
                    payload = DESCRIPTORS[value][:length]
                elif mode == 0x21 and request == 9:
                    num_lock = value == 0x200 and data[SETUP.size:] == b"\x01"
                elif mode != 0x21 or request not in (10, 11):
                    status = 4  # STALL unsupported requests
                actual = len(payload) if mode & 128 else length
                send(CONTROL, SETUP.pack(ep, request, mode, status, value, index, actual) + payload, serial)
            else:
                raise RuntimeError(f"unexpected usbredir packet type {kind}")

        def type_command(command):
            for char in command + "\n":
                usage = {" ": 44, "\n": 40}.get(char, ord(char) - ord("a") + 4)
                for code in (usage, 0):  # Press and release, one boot report each.
                    send(INTERRUPT, struct.pack("<BBH8B", 0x81, 0, 8, 0, 0, code, 0, 0, 0, 0, 0))
                    time.sleep(0.05)

        yield type_command
