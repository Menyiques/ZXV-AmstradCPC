#!/usr/bin/env python3
"""mkcdt.py - Hace una cinta .cdt del CPC con ficheros, en el formato de la ROM.

uso: mkcdt.py salida.cdt fichero[:NOMBRE[:tipo[:carga[:entrada]]]] ...

Cada fichero va como lo grabaría SAVE en la cinta a 1000 baudios: bloques de
2 KB, cada uno con su registro de cabecera (sincronismo 0x2C) y su registro
de datos (0x16), en bloques 0x11 del TZX. Si el fichero lleva la cabecera de
AMSDOS de 128 bytes (la de los discos), el nombre, el tipo y las direcciones
salen de ella; si no, de los dos puntos (tipo 0 BASIC, 2 binario; direcciones
en hexadecimal, 0x170 por omisión, la del BASIC).
"""
import os, struct, sys

ONE, ZERO = 2333, 1167                  # pulsos de 667 y 333 us, en T de 3,5 MHz


def crc16(data):
    c = 0xFFFF
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c ^ 0xFFFF


def record(sync, data):
    """Un registro: el sincronismo, trozos de 256 bytes con su CRC y la cola."""
    out = bytearray([sync])
    for i in range(0, max(len(data), 1), 256):
        seg = data[i:i + 256].ljust(256, b"\0")
        c = crc16(seg)
        out += seg + bytes([c >> 8, c & 255])
    return bytes(out) + b"\xff" * 4


def block11(data, pause):
    return (bytes([0x11]) + struct.pack("<HHHHHHBH", ONE, ZERO, ZERO, ZERO, ONE, 4096, 8, pause)
            + struct.pack("<I", len(data))[:3] + data)


def amsdos_header(d):
    if len(d) < 128 or sum(d[:67]) & 0xFFFF != d[67] | d[68] << 8:
        return None
    name = d[1:9].rstrip(b" ").decode("latin1")
    ext = d[9:12].rstrip(b" ").decode("latin1")
    return (name + ("." + ext if ext else ""), d[18], d[21] | d[22] << 8, d[26] | d[27] << 8,
            d[128:128 + (d[64] | d[65] << 8 | d[66] << 16)])


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    tape = bytearray(b"ZXTape!\x1a\x01\x14")
    for arg in sys.argv[2:]:
        p = arg.split(":")
        d = open(p[0], "rb").read()
        h = amsdos_header(d)
        if h:
            name, ftype, load, entry, body = h
        else:
            name, ftype, load, entry, body = os.path.splitext(os.path.basename(p[0]))[0].upper(), 0, 0x170, 0, d
        if len(p) > 1 and p[1]: name = p[1]
        if len(p) > 2 and p[2]: ftype = int(p[2], 0)
        if len(p) > 3 and p[3]: load = int(p[3], 16)
        if len(p) > 4 and p[4]: entry = int(p[4], 16)
        nb = max(1, (len(body) + 2047) // 2048)
        for b in range(nb):
            chunk = body[b * 2048:(b + 1) * 2048]
            hd = bytearray(64)
            hd[0:16] = name.encode("latin1")[:16].ljust(16, b"\0")
            hd[16] = b + 1
            hd[17] = 0xFF if b == nb - 1 else 0
            hd[18] = ftype
            hd[19:21] = struct.pack("<H", len(chunk))
            hd[21:23] = struct.pack("<H", (load + b * 2048) & 0xFFFF)
            hd[23] = 0xFF if b == 0 else 0
            hd[24:26] = struct.pack("<H", len(body) & 0xFFFF)
            hd[26:28] = struct.pack("<H", entry)
            tape += block11(record(0x2C, bytes(hd)), 15)
            tape += block11(record(0x16, chunk), 2000)
        print(f"{name}: tipo {ftype}, {len(body)} bytes en {load:#06x}, entrada {entry:#06x}, {nb} bloques")
    open(sys.argv[1], "wb").write(tape)


if __name__ == "__main__":
    main()
