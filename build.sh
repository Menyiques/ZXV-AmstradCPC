#!/bin/sh
# Compila cpc.zxv (un Amstrad CPC 464 y 6128 como programa nativo de ZX-V) con
# el SDK de ZX-V. z80.c y z80.h son el núcleo Z80 de ZXC (código propio);
# out/z80_fast.c sale de z80.c con la memoria en línea, que es más rápido:
# rmap[a >> 14][a] para leer y wmap[a >> 14][a] para escribir (cpc.c pone
# ahí los bancos de 16 KB y las ROM), con las esperas del CPC: cada acceso a
# la memoria empieza en un múltiplo de 4 T (las de E/S, en cpc.c).
set -e
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")"
SDK=sdk
MARCH=rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb_zcb_zcmp
mkdir -p out
{
  echo '#include <stdint.h>'
  echo '#include "z80.h"'
  echo 'extern uint8_t *rmap[4], *wmap[4];'
  echo 'void z80f_reset(Z80 *z);'
  echo '#define ZRD(a) ({ uint16_t a_ = (uint16_t)(a); z->cyc = (z->cyc + 3) & ~3; rmap[a_ >> 14][a_]; })'
  echo '#define ZWR(a, v) do { uint16_t a_ = (a); z->cyc = (z->cyc + 3) & ~3; wmap[a_ >> 14][a_] = (v); } while (0)'
  sed -e 's/z->bus\.mem_read(z->bus\.ctx, \([^;]*\));/ZRD(\1);/' \
      -e 's/z->bus\.mem_write(z->bus\.ctx, a, v);/ZWR(a, v);/' \
      -e 's/if (z->bus\.mem_idle) z->bus\.mem_idle(z->bus\.ctx, a, n);/if (0) {}/' \
      -e 's/\bz80_\(init\|reset\|step\|int\|nmi\)\b/z80f_\1/g' z80.c
} > out/z80_fast.c
riscv64-unknown-elf-gcc -O2 -march=$MARCH -mabi=ilp32 -ffreestanding -fno-builtin -Wall \
  -nostdlib -nostartfiles -I$SDK/include -I. -T $SDK/zxv.ld -Wl,--gc-sections $CFLAGS \
  $SDK/crt0.S cpc.c out/z80_fast.c -lgcc -o out/cpc.elf
riscv64-unknown-elf-objcopy -O binary -j .text -j .rodata -j .data -j .tdata out/cpc.elf out/cpc.bin
riscv64-unknown-elf-size out/cpc.elf
python tools/mkzxv.py out/cpc.elf out/cpc.bin out/cpc.zxv CPC 1
