#!/usr/bin/env python3
"""Merge multiple Intel HEX images into a single hex (address-aware).

Usage: python merge_hex.py <output.hex> <input1.hex> <input2.hex> [...]
"""
import sys


def parse_ihex(path):
    data = {}
    upper = 0
    with open(path, "r", encoding="ascii") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line:
                continue
            if not line.startswith(":"):
                raise ValueError(f"{path}:{lineno}: invalid line")
            try:
                b = bytes.fromhex(line[1:])
            except ValueError as e:
                raise ValueError(f"{path}:{lineno}: bad hex: {e}")
            count = b[0]
            addr = (b[1] << 8) | b[2]
            rtype = b[3]
            payload = b[4:4 + count]
            if len(payload) != count:
                raise ValueError(f"{path}:{lineno}: truncated record")
            if rtype == 0x00:  # data
                base = upper + addr
                for i, byte in enumerate(payload):
                    a = base + i
                    if a in data and data[a] != byte:
                        raise ValueError(f"overlap conflict at 0x{a:08X} in {path}")
                    data[a] = byte
            elif rtype == 0x04:  # extended linear address
                upper = int.from_bytes(payload, "big") << 16
            elif rtype == 0x01:  # EOF
                break
            elif rtype in (0x02, 0x03, 0x05):
                pass  # segment address / start address: not needed for nRF
            else:
                raise ValueError(f"{path}:{lineno}: unknown record type {rtype}")
    return data


def checksum(record_bytes):
    return (-sum(record_bytes)) & 0xFF


def write_ihex(data, path):
    addrs = sorted(data)
    if not addrs:
        raise ValueError("no data to write")
    with open(path, "w", encoding="ascii", newline="\n") as f:
        upper = -1
        i = 0
        while i < len(addrs):
            start = addrs[i]
            chunk = []
            j = i
            while j < len(addrs) and len(chunk) < 16 and addrs[j] == start + len(chunk):
                chunk.append(addrs[j])
                j += 1
            base = start >> 16
            if base != upper:
                rec = bytes([0x02, 0x00, 0x00, 0x04, (base >> 8) & 0xFF, base & 0xFF])
                f.write(":" + rec.hex().upper() + f"{checksum(rec):02X}\n")
                upper = base
            offset = start & 0xFFFF
            payload = bytes(data[a] for a in chunk)
            rec = bytes([len(payload), (offset >> 8) & 0xFF, offset & 0xFF, 0x00]) + payload
            f.write(":" + rec.hex().upper() + f"{checksum(rec):02X}\n")
            i = j
        f.write(":00000001FF\n")


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(1)
    out = sys.argv[1]
    merged = {}
    for p in sys.argv[2:]:
        part = parse_ihex(p)
        for a, v in part.items():
            if a in merged and merged[a] != v:
                raise ValueError(f"conflict at 0x{a:08X} between input files")
            merged[a] = v
        lo = min(part) if part else 0
        hi = max(part) if part else 0
        print(f"{p}: {len(part)} bytes, 0x{lo:08X}..0x{hi:08X}")
    write_ihex(merged, out)
    lo = min(merged)
    hi = max(merged)
    print(f"-> {out}: {len(merged)} bytes, 0x{lo:08X}..0x{hi:08X}")


if __name__ == "__main__":
    main()
