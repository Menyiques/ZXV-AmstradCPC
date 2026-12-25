#!/usr/bin/env python3
"""mkdsk.py - Hace un disco .dsk del CPC (formato de datos de AMSDOS) con ficheros.

uso: mkdsk.py salida.dsk fichero[:NOMBRE.EXT[:tipo[:carga[:entrada]]]] ...

El disco es el de siempre: 40 pistas de una cara, 9 sectores de 512 bytes
(0xC1-0xC9), el directorio en los 4 primeros de la pista 0 y bloques de
1 KB. Cada fichero lleva la cabecera de AMSDOS de 128 bytes (como lo
grabaría SAVE); si ya la trae, se deja como está. Tipos: 0 BASIC, 2 binario
(direcciones en hexadecimal; 0x170 por omisión, la del BASIC).
"""
import os, struct, sys

TRACKS, SECS, SSIZE = 40, 9, 512


def amsdos_header(name, ext, typ, load, entry, length):
    h = bytearray(128)
    h[1:9] = name.ljust(8).encode()[:8]
    h[9:12] = ext.ljust(3).encode()[:3]
    h[18] = typ
    struct.pack_into("<HHBHH", h, 19, 0, load, 0xFF, length, entry)
    h[64:67] = struct.pack("<I", length)[:3]
    struct.pack_into("<H", h, 67, sum(h[:67]) & 0xFFFF)
    return bytes(h)


def has_header(d):
    return len(d) >= 128 and struct.unpack_from("<H", d, 67)[0] == sum(d[:67]) & 0xFFFF and any(d[1:12])


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    disk = bytearray(TRACKS * SECS * SSIZE)
    disk[0:4 * SSIZE] = b"\xe5" * (4 * SSIZE)          # el directorio vacío
    nent, block = 0, 2
    for arg in sys.argv[2:]:
        p = arg.split(":")
        d = open(p[0], "rb").read()
        base = os.path.basename(p[0]).upper()
        full = p[1].upper() if len(p) > 1 and p[1] else base
        name, _, ext = full.partition(".")
        typ = int(p[2]) if len(p) > 2 else (0 if ext == "BAS" else 2)
        load = int(p[3], 16) if len(p) > 3 else 0x170
        entry = int(p[4], 16) if len(p) > 4 else load
        if not has_header(d):
            d = amsdos_header(name, ext, typ, load, entry, len(d)) + d
        nblk = (len(d) + 1023) // 1024
        for x in range(0, max(nblk, 1), 16):            # una entrada cada 16 KB
            blks = list(range(block + x, block + min(nblk, x + 16)))
            recs = min(128, (len(d) - x * 1024 + 127) // 128)
            e = bytearray(32)
            e[1:9] = name.ljust(8).encode()[:8]
            e[9:12] = ext.ljust(3).encode()[:3]
            e[12] = x // 16
            e[15] = recs
            e[16:16 + len(blks)] = bytes(blks)
            disk[nent * 32:nent * 32 + 32] = e
            nent += 1
        for i in range(nblk):
            chunk = d[i * 1024:(i + 1) * 1024].ljust(1024, b"\x1a")
            for k in range(2):
                lsn = (block + i) * 2 + k
                disk[lsn * SSIZE:(lsn + 1) * SSIZE] = chunk[k * SSIZE:(k + 1) * SSIZE]
        block += nblk
        print("%s.%s: %d bytes, %d bloques" % (name, ext, len(d), nblk))
    out = bytearray(b"MV - CPCEMU Disk-File\r\nDisk-Info\r\n".ljust(0x22, b"\0"))
    out += b"mkdsk.py".ljust(14, b"\0")
    out += bytes([TRACKS, 1]) + struct.pack("<H", 0x100 + SECS * SSIZE)
    out = out.ljust(256, b"\0")
    for t in range(TRACKS):
        th = bytearray(b"Track-Info\r\n".ljust(16, b"\0"))
        th += bytes([t, 0, 0, 0, 2, SECS, 0x4E, 0xE5])
        for s in range(SECS):
            th += bytes([t, 0, 0xC1 + s, 2, 0, 0, 0, 0])
        out += th.ljust(256, b"\0")
        out += disk[t * SECS * SSIZE:(t + 1) * SECS * SSIZE]
    open(sys.argv[1], "wb").write(out)


if __name__ == "__main__":
    main()
