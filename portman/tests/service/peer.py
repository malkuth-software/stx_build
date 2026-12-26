#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Small independent test peer. No compiler or external tools."""
import struct
import sys

HEADER = struct.Struct("<IHHQ")
source = sys.stdin.buffer
sink = sys.stdout.buffer


def read():
    data = source.read(16)
    if not data:
        return 0, 0, b""
    n, version, kind, job = HEADER.unpack(data)
    payload = source.read(n)
    if version != 1 or len(payload) != n:
        raise ValueError("invalid frame")
    return kind, job, payload


def send(data):
    # Short writes exercise frames split across a field.
    for i in range(0, len(data), 3):
        sink.write(data[i:i+3])
        sink.flush()


def check(job, payload):
    tool, timeout, argc, envc = struct.unpack_from("<4I", payload)
    if timeout == 0 or job == 0:
        raise ValueError("bad request")
    count = argc + (0 if envc == 0xffffffff else envc) + 2
    fields = []
    offset = 16
    for _ in range(count):
        size, = struct.unpack_from("<I", payload, offset)
        offset += 4
        fields.append(payload[offset:offset + size])
        offset += size
    if offset != len(payload):
        raise ValueError("bad extents")
    if fields[1:2] == [b"fixture"]:
        if tool != 1 or argc != 4 or envc != 2:
            raise ValueError("bad counts")
        if fields[1:] != [b"fixture", b"", b"a b", "λ".encode(), b"A=first", b"A=second", b"\x00s\xff"]:
            raise ValueError("bad word")
    return fields[1] if argc else b""


def main():
    last = 0
    cancels = 0
    while True:
        kind, job, payload = read()
        if kind in (0, 3):
            return
        if kind == 5:
            send(HEADER.pack(48, 1, 131, 0) + struct.pack("<6Q", last, last, last, cancels, 0, 0))
            continue
        if kind != 1 or job <= last:
            raise ValueError("bad submission")
        last = job
        test = check(job, payload)
        if test == b"invalid-id":
            send(HEADER.pack(0, 1, 128, job + 1))
            return
        if test == b"unaccepted":
            send(HEADER.pack(16, 1, 129, job) + bytes(16))
            return
        if test == b"refuse":
            send(HEADER.pack(8, 1, 129, job) + struct.pack("<II", 2, 2))
            continue
        send(HEADER.pack(0, 1, 128, job))
        if test == b"cancel":
            if read() != (2, job, b""):
                raise ValueError("missing cancellation")
            cancels += 1
            send(HEADER.pack(8, 1, 129, job) + struct.pack("<II", 3, 12))
            continue
        if test == b"too-large":
            send(HEADER.pack(0xffffffff, 1, 129, job))
            return
        if test == b"bad-count":
            send(HEADER.pack(16, 1, 129, job) + struct.pack("<III", 0, 0, 10))
            return
        if test == b"cut":
            send(HEADER.pack(16, 1, 129, job) + bytes(15))
            return
        if test == b"no-result":
            return
        if test == b"double":
            send(HEADER.pack(0, 1, 128, job))
            return
        if test == b"heartbeat-zero":
            send(HEADER.pack(8, 1, 130, 0) + bytes(8))
            return
        sequence = struct.pack("<Q", job)
        send(HEADER.pack(8, 1, 130, 0) + sequence)
        if read() != (4, 0, sequence):
            raise ValueError("missing acknowledgement")
        if test == b"replay":
            send(HEADER.pack(8, 1, 130, 0) + sequence)
            return
        status = 7 if test == b"exit" else 0
        payload = struct.pack("<III", 0, status, 2) + b"\x00\xff" + struct.pack("<I", 1) + b"!"
        reply = HEADER.pack(len(payload), 1, 129, job) + payload
        send(reply)
        if test == b"duplicate":
            send(reply)
            return


if __name__ == "__main__":
    main()
