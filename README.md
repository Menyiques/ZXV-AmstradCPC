# ZXV-AmstradCPC: un Amstrad CPC 464 y 6128 en ZX-V

Programa nativo de [ZX-V](https://github.com/cronomantic/ZX-V) (`cpc.zxv`)
que funciona en cualquier ZX-V (la máquina de las dos Pico 2, el emulador
oficial o [ZXV-Pi](https://github.com/Menyiques/ZXV-Pi)). Hermano de
[ZXV-Spectrum](https://github.com/Menyiques/ZXV-Spectrum), del que toma el
Z80 (`z80.c`, `z80.h`: el núcleo de ZXC, código propio, exacto al ciclo de
máquina; `build.sh` lo compila con la memoria en línea y las esperas del
CPC), el selector de ficheros y el motor de cintas TZX (un `.cdt` es un TZX).

**Las ROM del CPC no van con el programa.** Hay que ponerlas en la misma
carpeta que `cpc.zxv`:

| Modelo | Ficheros (cualquiera de las dos formas) |
|---|---|
| 464  | `os464.rom` + `basic1-0.rom` (16 KB cada una), o `cpc464.rom` (32 KB: sistema y BASIC) |
| 6128 | `os6128.rom` + `basic1-1.rom`, o `cpc6128.rom` (32 KB) |
| disco (6128) | `amsdos.rom` o `cpcados.rom` (16 KB) |

## Uso

1. Copia `cpc.zxv`, las ROM y tus `.cdt`, `.dsk` o `.sna` en una carpeta de
   la tarjeta (en ZXV-Pi, la carpeta `zxv`).
2. En el BASIC de ZX-V: `LOAD "cpc"`.
3. Sale el selector: flechas para elegir, **Intro** abre y arranca,
   **F3** mete la cinta o el disco sin reiniciar, **F2** cambia entre 464 y
   6128, **F4** saca cinta y disco, **F5** reinicia, Retroceso sube de
   carpeta, una letra salta, **Esc** vuelve al CPC, **F10** al BASIC de ZX-V.

Al abrir un `.cdt` se reinicia el modelo elegido y se teclea solo
`RUN"` (en el 6128, antes `|TAPE`). Al abrir un `.dsk` se pasa al 6128 si
hace falta y se teclea `RUN"` con el programa de arranque del disco (`DISC`
o `DISK`, si no el primer `.BAS`, el primero sin extensión, el primer
`.BIN`...) o `|CPM` si es un disco de sistema. Los `.sna` (versiones 1, 2
y 3) eligen el modelo solos.

Durante el juego: **F1** el selector, **F5** reiniciar, **F9** guardar un
snapshot (`cpcNN.sna` en la carpeta del programa), **F10** volver al BASIC
de ZX-V.

Teclado por posición, como en el CPC: Intro = RETURN, Retroceso = DEL,
Supr = CLR, Alt, Insert o Fin = COPY, Bloq Mayús = CAPS LOCK, el teclado
numérico = f0-f9, f. y ENTER pequeño; los cursores son los del CPC. El
mando 1 es el joystick 0 del CPC y el mando 2, el joystick 1; los botones 1 y
2 son los fuegos 1 y 2.

## Qué hace (fase 1, 25-12-2026)

- Z80 a 4 MHz con las esperas del CPC: cada acceso a memoria se redondea
  a 4 T (1 µs) y la E/S también (OUT (C),r = 4 µs, OUT (n),A = 3 µs).
- Gate Array: modos 0, 1, 2 (y el 3, no documentado), la paleta de 27
  colores, el borde, la configuración de ROM baja/alta y la interrupción
  cada 52 líneas con su reajuste en el VSYNC.
- CRTC 6845 por línea: R0-R9, R12-R13; el VSYNC, la línea de cada fila y
  la dirección de la pantalla se toman en cada línea, así que los cambios
  de modo y de color a media pantalla (rasters) salen en su línea.
- PPI 8255: la matriz del teclado (10 filas), los mandos, el motor y la
  lectura de la cinta, y el AY por el puerto C.
- AY: al AY de ZX-V por la cola con marca de tiempo; el CPC lo lleva a
  1 MHz y ZX-V a 1,7734 MHz, así que los periodos de tono, ruido y
  envolvente se multiplican por 1,7734.
- 6128: 128 KB con las configuraciones de banco del puerto 0x7Fxx, el
  uPD765 con `.dsk` normal y extendido (leer, escribir, buscar, leer ID,
  estado; formatear contesta que el disco está protegido) y la ROM AMSDOS en la ROM alta 7.
- Cintas `.cdt`: el generador de pulsos de ZXV-Spectrum (tiempos de 3,5 MHz
  pasados a 4 MHz), el motor por el bit 4 del puerto C. Cuando el
  firmware llama a CAS READ con un bloque normal delante, se carga al
  instante (los cargadores propios leen los pulsos). Mientras la cinta
  anda, la emulación va tan deprisa como puede, sin sonido, y el bucle de
  espera del motor de la ROM se salta de golpe.
- Pantalla: las 200 líneas del CPC se pintan en las filas 0-199 de la
  página oculta y la tabla por línea de ZX-V las estira a 384; de ancho,
  los 80 bytes de cada línea van a 512 puntos (modo 1 x1,6, modo 0 x3,2,
  modo 2 x0,8 mezclando dos puntos en un color intermedio). Los colores de
  cada línea se reparten entre las cuatro paletas de ZX-V.
- 50 imágenes por segundo: 5 de cada 6 VBLANK de ZX-V.

## Pruebas hechas (en el simulador de ZXV-Pi, `pc/`)

- El BASIC 1.0 del 464 y el 1.1 del 6128 arrancan ("Ready") y se puede
  escribir (`PRINT 3*7`).
- Un `.dsk` propio en el 6128: arranca solo con `RUN"DISC`, carga la
  pantalla de título y suena la música del AY.
- Un `.cdt` hecho con `tools/mkcdt.py` (un juego en BASIC y su pantalla) en
  el 464: `RUN"`, todos los bloques por CAS READ, sale la pantalla y el
  juego anda.
- `SOUND 1,284,200`: 220 Hz durante 2 s por el canal izquierdo (ABC).
- `MODE 2`: 80 columnas legibles.
- F9 en mitad del juego guarda `cpc00.sna`; al abrirlo, el juego sigue.

Coste: un 6128 con la pantalla de título y música ocupa la mitad de los
144 MHz de ZX-V.

Falta probar: cargadores con pulsos propios (Speedlock y demás), la carga
de cinta en el 6128, los mandos, las rasters de demos reales y escribir en
un disco.

## Herramientas

`tools/mkcdt.py` hace un `.cdt` a partir de ficheros (con o sin cabecera
AMSDOS):

    python tools/mkcdt.py salida.cdt fichero[:NOMBRE[:tipo[:carga[:entrada]]]] ...

## Compilar

Hace falta `riscv64-unknown-elf-gcc` (en Windows, el de MSYS2 en
`C:\msys64\mingw64`, que `build.sh` pone en el PATH) y Python 3:

    sh build.sh

Sale `out/cpc.zxv`. `sdk/` es la parte del SDK de ZX-V que hace falta
(`crt0.S`, `zxv.ld`, `zxv.h` y `zxv_api.h`), copiada del repositorio de
ZX-V; `tools/mkzxv.py` hace el `.zxv` a partir del ELF.

## Licencia

ZXV-AmstradCPC se publica con la licencia **GPL 3** (`LICENSE`). El SDK de
ZX-V (`sdk/`) es MIT, © Cronomantic (`sdk/LICENSE`). No incluye ninguna
ROM: ni las del CPC (© Amstrad, las pone el usuario) ni la de ZX-V.
