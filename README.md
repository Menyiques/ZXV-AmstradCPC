# ZXV-AmstradCPC: un Amstrad CPC 464 y 6128 en ZX-V

Programa nativo de [ZX-V](https://github.com/cronomantic/ZX-V) (`cpc.zxv`)
que funciona en cualquier ZX-V (la máquina de las dos Pico 2, el emulador
oficial o [ZXV-Pi](https://github.com/Menyiques/ZXV-Pi)). Hermano de
[ZXV-Spectrum](https://github.com/Menyiques/ZXV-Spectrum), del que toma el
Z80 (`z80.c`, `z80.h`: el núcleo de ZXC, código propio, exacto al ciclo de
máquina; `build.sh` lo compila con la memoria en línea y las esperas del
CPC), el selector de ficheros y el motor de cintas TZX (un `.cdt` es un TZX).

**Las ROM del CPC no van con el programa.** Hay que ponerlas en la misma
carpeta que `cpc.zxv` (se leen siempre de ahí, aunque el selector esté en
otra carpeta):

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
   carpeta, una letra salta, **F6** quita o pone la carga rápida de cinta,
   **Esc** vuelve al CPC, **F10** al BASIC de ZX-V.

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

## Qué hace (fase 2, 25-12-2026)

- Z80 a 4 MHz con las esperas del CPC: cada acceso a memoria se redondea
  a 4 T (1 µs) y la E/S también (OUT (C),r = 4 µs, OUT (n),A = 3 µs).
- Gate Array: modos 0, 1, 2 (y el 3, no documentado), la paleta de 27
  colores, el borde, la configuración de ROM baja/alta y la interrupción
  cada 52 líneas con su reajuste en el VSYNC.
- CRTC 6845 por línea: R0-R9, R12-R13; el VSYNC, la línea de cada fila y
  la dirección de la pantalla se toman en cada línea, así que los cambios
  de modo y de color a media pantalla (rasters) salen en su línea, y los
  cambios de color a media línea, en su carácter.
- PPI 8255: la matriz del teclado (10 filas), los mandos, el motor y la
  lectura de la cinta, y el AY por el puerto C.
- AY: al AY de ZX-V por la cola con marca de tiempo; el CPC lo lleva a
  1 MHz y ZX-V a 1,7734 MHz, así que los periodos de tono, ruido y
  envolvente se multiplican por 1,7734.
- 6128: 128 KB con las configuraciones de banco del puerto 0x7Fxx, el
  uPD765 con `.dsk` normal y extendido (leer, escribir, buscar, leer ID, estado,
  formatear) y la ROM AMSDOS en la ROM alta 7. Lo que se escribe va al
  `.dsk` de la tarjeta: si una pista formateada no cabe, crece al final del
  fichero o el fichero se rehace (un disco normal pasa a extendido cuando
  hace falta). Las protecciones de siempre: sectores con números raros,
  tamaños mezclados, sectores repetidos en la pista (cada lectura da el
  siguiente, como al girar el disco) y sectores débiles (varias copias en el
  `.dsk` extendido, una distinta en cada lectura).
- Cintas `.cdt`: el generador de pulsos de ZXV-Spectrum (tiempos de 3,5 MHz
  pasados a 4 MHz), con todos sus tipos de bloque, el motor por el bit 4
  del puerto C. La cinta empieza a andar (el PLAY) cuando el programa lee el
  puerto B como un cargador. Cuando el firmware llama a CAS READ (en el 464
  y en el 6128) con un bloque normal delante, se carga al instante; los
  cargadores propios leen los pulsos. Mientras la cinta anda, la emulación
  va tan deprisa como puede, sin sonido y dibujando una imagen de cada
  ocho, y se saltan de golpe el bucle de flancos de la ROM, el de espera
  del motor y, en los cargadores propios, el bucle de flancos al estilo del
  Spectrum (`INC B / RET Z / ... / IN / XOR C / AND 0x80 / JR Z`) y el
  retardo `DEC A / JR NZ`: Kitsune's Curse carga en 65 s en vez de 165.
  Con **F6** (en el selector) la carga rápida se quita: la cinta va a su
  velocidad, con la pantalla y los mensajes de la ROM.
- Pantalla: cada línea del CPC se pinta al acabar, con la paleta y el modo
  del principio de la línea y los cambios de color que hubo en ella. Hay
  dos ventanas: la normal (40 caracteres x 200 líneas) y la de overscan
  (48 x 272, con el borde de alrededor), que se elige sola cuando el CRTC
  enseña algo fuera de la normal tres imágenes seguidas (no al arrancar)
  y se deja tras un segundo sin. La normal va al doble exacto de alto,
  cada línea del CPC en dos de ZX-V como en ZXV-Spectrum: caben 192 de sus
  200 filas; si la pantalla usa las 200, se esconden 8 de un solo color
  arriba o abajo (y si no las hay, 4 y 4). La de overscan se estira a las
  384 líneas. De ancho, cada línea va a 512
  puntos (modo 0, 1 y 2 con un color intermedio donde dos puntos caen en
  uno). Los colores de cada línea se reparten entre las cuatro paletas de
  ZX-V.
- Snapshots: se leen los `.sna` 1, 2 y 3 (comprimidos o no); F9 guarda la
  versión 3, con el estado del CRTC y del Gate Array.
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
- F9 en mitad del juego guarda `cpc00.sna` (versión 3); al abrirlo, el juego
  sigue donde estaba.
- La carga por pulsos, sin el atajo de CAS READ: el mismo `.cdt` carga por
  el bucle de la ROM (acelerado).
- Un cargador turbo propio (bloques 0x12, 0x13 y 0x14 del TZX, 13 µs por
  vuelta, tonos y bits con otros tiempos): carga 4 KB con la suma bien, en
  el 464 y en el 6128.
- La cinta en el 6128 (`|TAPE` y `RUN"`): el juego en BASIC carga y anda.
- Una prueba propia de pantalla: overscan de 48 caracteres, rayas de
  colores en el borde de fuera (una por línea), el color 0 cambiado a media
  línea y el modo 0 abajo; sale todo en su sitio.
- Una prueba propia del FDC (a mano, sin AMSDOS): formatea una pista con 5
  sectores de 1 KB (crece al final), una pista 40 nueva y una pista de 10
  sectores en medio (el fichero se rehace); escribe y vuelve a leer cada
  una igual; el directorio sigue entero; un sector débil da una copia
  distinta en cada lectura y uno repetido, las dos por turno.
- El teclado: todas las teclas que llegan del PC (letras, números, Tab,
  coma, punto, barra, cursores, Supr, Intro, Esc) en su sitio de la matriz;
  el mando 1, en la fila 9 con sus seis bits.
- El AY: tonos de periodo 100, 1000 y 2000 dan 625, 62,5 y 31 Hz (lo que
  da el AY a 1 MHz), y la envolvente y el ruido suenan en su canal.

Coste (tiempo de ZX-V por imagen del CPC, que dura 20 ms): el BASIC, 11 ms;
un juego en BASIC, 13 ms; el 6128 con un disco y música, 13 ms (16 en lo
peor); la prueba de overscan con rayas y cambios a media línea, 14 ms. Es
decir, entre el 55 y el 70 % de ZX-V. `CFLAGS=-DMEASURE sh build.sh` hace
una versión que lo apunta en `medida.txt`.

Con programas de verdad (de descarga libre; no van en el repositorio):

| Programa | Qué es | Resultado |
|---|---|---|
| Batman Forever (Batman Group, 2011), disco de dos caras | demo de overscan y trucos del CRTC | llega hasta el final de lo probado (unos 3 minutos): imágenes de overscan, rasters, textos; una escena enseña ruido en la mitad de abajo (sin referencia para saber si es así). 14,7 ms por imagen de media |
| Phortem (Condense, 2013) | demo | arranca y pasa por varias partes con imágenes de overscan; 14 ms |
| Still Rising (Vanity) | demo | anda; 17,2 ms |
| Megablasters (2015) | juego de 128K en disco | la introducción y sus textos |
| Kitsune's Curse (usebox, 2020), `.cdt` y `.dsk` | juego con música de Arkos | carga de las dos formas, el menú responde y se juega; suena la música |
| Cheman (The Mojon Twins, 2019), `.cdt` | juego con cargador propio | carga (pantalla de carga y rayas en el borde), se juega con música en estéreo |
| Amstrad Diagnostics 1.3 | pruebas del CPC | CPC 6128, CRTC 0, 128 KB, FDC detectado; RAM baja y alta, bien |
| Music Compilation 2022 | disco de música | arranca y enseña el menú (el simulador no pulsa Mayúsculas para elegir) |
| SHAKER 2.7 | pruebas del CRTC | arranca el menú de pruebas (sin fotos de referencia para comparar) |

Lo que salió de estas pruebas y está arreglado: las filas de la ventana de
overscan por debajo de la VSYNC quedaban sin pintar; cada tecla se mantiene
al menos 80 ms (hay menús que miran el teclado cada pocas imágenes); el
CRTC 0 toma la dirección de la fila siguiente cuando el contador llega a R1
(si R1 cambia a media línea, o no se alcanza, como en el CPC).

En la máquina de verdad (ZXV-Pi en una Raspberry Pi 3B): probada la 1.1.
El 464 va bien y el 6128 va algo justo; F2 cambia de modelo desde una
carpeta de juegos, la carga rápida de los cargadores propios y F6 van
bien, y F1 calla el sonido.

Falta probar: cargadores comerciales (Speedlock, Alkatraz...), que no hay
en descarga legal.

## Herramientas

`tools/mkcdt.py` hace un `.cdt` a partir de ficheros (con o sin cabecera
AMSDOS):

    python tools/mkcdt.py salida.cdt fichero[:NOMBRE[:tipo[:carga[:entrada]]]] ...

`tools/mkdsk.py` hace un `.dsk` de datos (40 pistas, 9 sectores de 512
bytes) con ficheros:

    python tools/mkdsk.py salida.dsk fichero[:NOMBRE.EXT[:tipo[:carga[:entrada]]]] ...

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
