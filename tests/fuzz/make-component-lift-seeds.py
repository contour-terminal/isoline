#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes the component_lift fuzz target's seeds (seeds/component_lift/): one input per signature of
ComponentFuzzTargets.cpp's LiftTypes, in the layout runLift() reads, each lifting without a trap, and the
string signature in every encoding.

The layout: one byte naming the signature, one the string encoding (0 UTF-8, 1 UTF-16, 2 Latin-1+UTF-16)
with bit 7 selecting a 64-bit memory (MEMORY64: every pointer and length an i64, eight bytes in memory),
16 core values of eight little-endian bytes each, then the memory's bytes.

    python3 -I tests/fuzz/make-component-lift-seeds.py tests/fuzz/seeds/component_lift
"""

import pathlib
import struct
import sys

FLAT = 16
MEMORY64 = 0x80


def seed(signature, encoding, flat, memory=b""):
    values = list(flat) + [0] * (FLAT - len(flat))
    return bytes([signature, encoding]) + b"".join(struct.pack("<Q", value) for value in values) + memory


def memoryWith(size, placed):
    """size zero bytes, each (offset, bytes) of placed written at its offset."""
    memory = bytearray(size)
    for offset, data in placed:
        memory[offset:offset + len(data)] = data
    return bytes(memory)


def seeds():
    f32 = struct.unpack("<I", struct.pack("<f", 1.5))[0]
    f64 = struct.unpack("<Q", struct.pack("<d", -2.25))[0]
    yield "scalars", seed(0, 0, [200, 60000, 4000000000, 2**63, f32, f64, ord("x"), 1])
    texts = {0: b"hello", 1: "hello".encode("utf-16-le"), 2: b"hello"}
    for encoding, text in texts.items():
        length = 5
        yield f"string-{encoding}", seed(1, encoding, [16, length], memoryWith(64, [(16, text)]))
    pairs = struct.pack("<IIII", 48, 3, 56, 2)
    yield "lists", seed(2, 0, [16, 4, 32, 2], memoryWith(64, [(16, b"\x01\x02\x03\x04"), (32, pairs),
                                                               (48, b"abc"), (56, b"de")]))
    yield "record-variant", seed(3, 0, [7, 16, 3, f64, 1, 24, 2], memoryWith(64, [(16, b"rec"), (24, b"va")]))
    yield "option-result-tuple", seed(4, 0, [1, 16, 2, 0, 24, 1, ord("y"), 0, 0],
                                      memoryWith(64, [(16, struct.pack("<II", 5, 6)), (24, b"r")]))
    yield "flags-enum-nested", seed(5, 0, [0x1FF, 2, 0, 0])
    yield "map", seed(6, 0, [0, 0])
    yield "spilled", seed(7, 0, [16], memoryWith(256, []))
    yield "fixed-list", seed(8, 0, [1, 0x1234, 0xFFFF])
    yield "fixed-tuple", seed(9, 0, [16, 3, 7, 9], memoryWith(64, [(16, b"abc")]))

    # A 64-bit memory: pointers and lengths are i64 flat and eight bytes each in memory.
    for encoding, text in texts.items():
        yield f"memory64-string-{encoding}", seed(1, MEMORY64 | encoding, [16, 5], memoryWith(64, [(16, text)]))
    pairs64 = struct.pack("<QQQQ", 80, 3, 88, 2)
    yield "memory64-lists", seed(2, MEMORY64, [16, 4, 48, 2],
                                 memoryWith(96, [(16, b"\x01\x02\x03\x04"), (48, pairs64), (80, b"abc"), (88, b"de")]))
    yield "memory64-fixed-tuple", seed(9, MEMORY64, [16, 3, 7, 9], memoryWith(64, [(16, b"abc")]))
    yield "memory64-spilled", seed(7, MEMORY64, [16], memoryWith(256, []))


def main():
    directory = pathlib.Path(sys.argv[1])
    directory.mkdir(parents=True, exist_ok=True)
    for name, data in seeds():
        (directory / name).write_bytes(data)


if __name__ == "__main__":
    main()
