/*
 * cpc.c - Un Amstrad CPC 464 y 6128 como programa nativo de ZX-V.
 *
 * El Z80 es el núcleo de ZXC (z80.c, exacto al ciclo de máquina) con la
 * memoria en línea (build.sh hace z80_fast.c), paginada de 16 en 16 KB, con
 * las esperas del CPC: cada acceso a la memoria empieza en un múltiplo de
 * 4 T y cada acceso de E/S en uno de 4 T menos uno, así que cada
 * instrucción dura lo mismo que en un CPC (en microsegundos enteros).
 * Las ROM del CPC no van con el programa: se leen de la carpeta desde la
 * que se arranca (os464.rom y basic1-0.rom, o cpc464.rom con las dos; para
 * el 6128, os6128.rom y basic1-1.rom, o cpc6128.rom, y amsdos.rom).
 *
 * - 50 imágenes por segundo: una por cada VSYNC del CRTC (79.872 T a 4 MHz
 *   con los valores normales).
 * - Gate Array: modos 0, 1, 2 y 3, los 27 colores, la interrupción cada 52
 *   líneas (y su ajuste con la VSYNC) y la paginación de la ROM.
 * - CRTC 6845 por líneas: tamaños, posición, dirección de la pantalla y
 *   VSYNC. Cada línea se dibuja cuando el haz llega a ella, con la paleta y
 *   el modo de ese momento (rayas, cambios de modo a media pantalla).
 * - PPI 8255: el teclado (la matriz de 10 filas), los dos mandos, la VSYNC,
 *   el motor y la lectura de la cinta.
 * - AY-3-8912 por el AY de ZX-V con la hora de cada escritura; el del CPC va
 *   a 1 MHz y el de ZX-V a 1,7734 MHz, así que los periodos se multiplican.
 * - 6128: 128 KB (los bancos 4-7 por el puerto 0x7Fxx) y el FDC uPD765 con
 *   discos .dsk (normales y extendidos): leer, escribir (también la marca de
 *   borrado), formatear (la pista crece, se añade o el fichero se rehace;
 *   un disco normal pasa a extendido si hace falta), sectores repetidos y
 *   débiles (varias copias, una distinta en cada lectura).
 * - Cinta: .cdt (que son TZX) pulso a pulso por el bit 7 del puerto B, con el
 *   motor del CPC; los bloques que lee CAS READ de la ROM se cargan al
 *   instante, en el 464 y en el 6128. La cinta empieza a andar cuando el
 *   programa lee el puerto B como un cargador (es el PLAY). Mientras anda,
 *   la emulación va todo lo deprisa que puede, sin sonido, y se saltan de
 *   golpe el bucle de flancos de la ROM y los de los cargadores al estilo
 *   del Spectrum. F6 en el selector quita la carga rápida.
 * - Snapshots .sna: se leen las versiones 1, 2 y 3 (comprimida o no) y se
 *   guarda la 3 (con el estado del CRTC y del Gate Array).
 * - Pantalla: el modo 1 de ZX-V (512 x 384, 4 bits por punto). Cada línea
 *   del CPC se dibuja al acabar, con la paleta y el modo del principio y los
 *   cambios de color a media línea (trozos con sus colores). Dos ventanas:
 *   la normal (40 caracteres x 200 líneas) y la de overscan (48 x 272), que
 *   se elige sola cuando el CRTC enseña algo fuera de la normal (tres
 *   imágenes seguidas, y no al arrancar). La tabla por línea de ZX-V pone la
 *   normal al doble exacto (192 de sus filas, escondiendo las de un solo
 *   color si sobran) y estira la de overscan a 384; las 4 paletas de ZX-V
 *   se reparten entre las líneas.
 * - Teclas: F1 el selector de ficheros, F5 reiniciar, F10 volver al BASIC de
 *   ZX-V; en el selector, F2 cambia de modelo.
 */
#include <stdint.h>
#include "zxv.h"
#include "zxv_api.h"
#include "z80.h"

void z80f_init(Z80 *z, Z80Bus bus);
void z80f_reset(Z80 *z);
int  z80f_step(Z80 *z);
int  z80f_int(Z80 *z);

void *memset(void *d, int c, uint32_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void *memcpy(void *d, const void *s, uint32_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }

#define REG8(a)  (*(volatile uint8_t *)(uintptr_t)(a))
#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))

/* ------------------------------------------------------------------ */
/* Dónde va cada cosa                                                   */
/*                                                                      */
/* En el modo 1 de ZX-V cada página de la VRAM son 384 líneas de 256    */
/* bytes, pero aquí solo se dibujan las 272 primeras (la tabla por línea */
/* dice qué línea de la página sale en cada línea de la pantalla). Lo de */
/* detrás (28 KB por página) es memoria del programa: dos bancos de la  */
/* RAM del CPC, la lista de bloques de la cinta y algunas tablas. La    */
/* lista del selector va en la página que no se ve mientras está.       */

#define ROWS       272
#define TAIL       (ROWS * 256)                  /* 0x11000 */
#define T0         (ZXV_VRAM0_BASE + TAIL)
#define T1         (ZXV_VRAM1_BASE + TAIL)
#define VRAM(p)    ((p) ? ZXV_VRAM1_BASE : ZXV_VRAM0_BASE)
#define MAXF       400                           /* ficheros en el selector */
#define MAXBLK     2048                          /* bloques de una cinta */

static uint8_t ram_lo[2][16384];                 /* bancos 2 y 3 */
static uint8_t *const ram_base[4] = {             /* bancos 0-3 */
    (uint8_t *)(uintptr_t)T0, (uint8_t *)(uintptr_t)T1, ram_lo[0], ram_lo[1],
};
static uint32_t *const blk_off = (uint32_t *)(uintptr_t)(T0 + 0x4000);       /* 8 KB */

static uint8_t ram_ext[4][16384];                /* bancos 4-7 (6128) */
static uint8_t rom_os[16384], rom_basic[16384], rom_dos[16384];
static int have464, have6128, have_dos;
uint8_t *rmap[4], *wmap[4];

static uint8_t *bank(int n) { return n < 4 ? ram_base[n] : ram_ext[n - 4]; }
static uint8_t rd(uint16_t a) { return rmap[a >> 14][a]; }
static void wr(uint16_t a, uint8_t v) { wmap[a >> 14][a] = v; }
static uint8_t *shifted(uint8_t *b, uint32_t base) { return (uint8_t *)((uintptr_t)b - base); }

/* ------------------------------------------------------------------ */
/* La máquina                                                           */

static Z80 z;
static int is6128;                   /* el modelo */
static uint8_t ga_pen, ga_col[17];   /* las plumas (16 = el borde), colores del hardware 0-31 */
static uint8_t ga_rmr, ga_mode;      /* modo y ROM */
static uint8_t ram_cfg, rom_sel;
static int r52, irq, vs_wait;        /* la interrupción del Gate Array */
static uint32_t frames;

/* La RAM según el puerto 0x7Fxx (6128): lo que se ve en cada 16 KB */
static const uint8_t cfg_banks[8][4] = {
    { 0, 1, 2, 3 }, { 0, 1, 2, 7 }, { 4, 5, 6, 7 }, { 0, 3, 2, 7 },
    { 0, 4, 2, 3 }, { 0, 5, 2, 3 }, { 0, 6, 2, 3 }, { 0, 7, 2, 3 },
};

static void map_update(void)
{
    const uint8_t *b = cfg_banks[is6128 ? ram_cfg & 7 : 0];
    for (int i = 0; i < 4; i++) wmap[i] = rmap[i] = shifted(bank(b[i]), (uint32_t)i * 0x4000);
    if (!(ga_rmr & 4)) rmap[0] = rom_os;
    if (!(ga_rmr & 8)) rmap[3] = shifted(is6128 && have_dos && rom_sel == 7 ? rom_dos : rom_basic, 0xC000);
}

/* ------------------------------------------------------------------ */
/* El CRTC 6845                                                         */
/*                                                                      */
/* Se lleva por líneas: al empezar cada una (line_start) se mira en qué */
/* fila y línea de carácter va, si se ve y dónde empieza en la memoria. */
/* La VSYNC empieza en la primera línea de la fila R7 y dura 16 líneas  */
/* (o lo que diga R3). La HSYNC, en el carácter R2 de cada línea.       */

static uint8_t crtc[18], crtc_sel;
static const uint8_t crtc_mask[18] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0x1F, 0x7F, 0x7F, 0xFF, 0x1F,
                                       0x7F, 0x1F, 0x3F, 0xFF, 0x3F, 0xFF, 0x3F, 0xFF };
static int vc, ra, adj, adj_n, vs_cnt, vdisp;
static uint32_t ma_row;              /* la dirección (MA) al principio de la fila */
/* El CRTC 0 toma la dirección de la fila siguiente cuando el contador de
   caracteres llega a R1 (en la última línea de la fila): si R1 cambia a
   media línea, vale el que había al pasar; si no llega (R1 > R0), la fila
   siguiente repite la dirección. lat: lo tomado en la línea (-1, nada);
   lat_hc: dónde se tomará. */
static int lat = -1, lat_hc;
uint32_t tr_n;
static int line_t;                   /* el T en que empezó la línea */
static int row_step(void) { return lat >= 0 ? lat : lat_hc; }

static void crtc_frame(void) { vc = 0; ra = 0; adj = 0; ma_row = (uint32_t)(crtc[12] << 8 | crtc[13]) & 0x3FFF; }

/* Pasa a la línea siguiente; 1 si en ella empieza la VSYNC */
static int crtc_line(void)
{
    if (vs_cnt) vs_cnt--;
    if (adj) {
        if (++adj_n >= crtc[5]) crtc_frame();
    } else if (ra >= crtc[9]) {
        ra = 0;
        if (vc >= crtc[4]) {
            if (crtc[5]) { adj = 1; adj_n = 0; vc = (vc + 1) & 127; if (row_step() >= 0) ma_row += (uint32_t)row_step(); }
            else crtc_frame();
        } else { vc = (vc + 1) & 127; if (row_step() >= 0) ma_row += (uint32_t)row_step(); }
    } else ra = (ra + 1) & 31;
    vdisp = !adj && vc < crtc[6];
    lat = -1; lat_hc = crtc[1] <= crtc[0] ? crtc[1] : -1;
    if (!adj && ra == 0 && vc == crtc[7] && !vs_cnt) {
        vs_cnt = crtc[3] >> 4 ? crtc[3] >> 4 : 16;
        vs_wait = 2;                             /* el Gate Array, 2 HSYNC después */
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Sonido: el AY del CPC por el AY de ZX-V                              */
/*                                                                      */
/* Cada escritura va por la cola con hora (zxv_ay_event) a la hora de   */
/* su T-estado: la imagen del CPC (unos 79.872 T) dura 20 ms en ZX-V, y */
/* snd_t0 es la hora del T 0 de la imagen en curso, unos 22 ms por      */
/* delante (la imagen se emula de golpe tras el VBLANK). El AY de ZX-V  */
/* va a 1,7734 MHz y el del CPC a 1 MHz: los periodos de los tonos, del */
/* ruido y de la envolvente se multiplican por 1,7734 (29055 / 16384).  */

/* Lo que no tiene prisa (el selector, los ficheros, los snapshots), compilado
   para ocupar poco: la memoria del programa va justa */
#define COLD __attribute__((cold))

#define SND_LEAD   22000u
static uint8_t psg[16], psg_sel;
static const uint8_t psg_mask[16] = { 0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF,
                                      0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F, 0xFF, 0xFF };
static int snd_on, turbo, no_draw;
static uint32_t snd_t0;

static uint32_t scale_period(uint32_t p, uint32_t max)
{
    if (!p) p = 1;
    p = (p * 29055u + 8192u) >> 14;
    return p > max ? max : p;
}

/* Lo que va al AY de ZX-V por el registro r del CPC, a la hora t */
static void psg_send(uint32_t t, int r)
{
    uint32_t p;
    switch (r) {
    case 0: case 1: case 2: case 3: case 4: case 5:
        r &= ~1;
        p = scale_period((uint32_t)psg[r] | (uint32_t)(psg[r + 1] & 15) << 8, 4095);
        zxv_ay_event(t, r, (int)(p & 255));
        zxv_ay_event(t, r + 1, (int)(p >> 8));
        break;
    case 6: zxv_ay_event(t, 6, (int)scale_period(psg[6] & 31, 31)); break;
    case 11: case 12:
        p = scale_period((uint32_t)psg[11] | (uint32_t)psg[12] << 8, 65535);
        zxv_ay_event(t, 11, (int)(p & 255));
        zxv_ay_event(t, 12, (int)(p >> 8));
        break;
    case 7: case 8: case 9: case 10: case 13: zxv_ay_event(t, r, psg[r]); break;
    default: break;
    }
}

static uint32_t snd_time(void) { return snd_t0 + (uint32_t)z.cyc * 625u / 2496u - ZXV_BEEP_LATENCY_US; }

static void psg_write(int r, uint8_t v)
{
    if (r > 15) return;
    psg[r] = v & psg_mask[r];
    if (snd_on && r < 14) psg_send(snd_time(), r);
}

static void ay_mute(void) { zxv_ay_write(8, 0); zxv_ay_write(9, 0); zxv_ay_write(10, 0); }

/* Callar: ya, y otra vez detrás de lo que queda en la cola con hora (hasta
   snd_t0, el final de la última imagen, y 1 ms más), que si no vuelve a dar volumen */
static void snd_silence(void)
{
    ay_mute();
    if (snd_on) for (int r = 8; r <= 10; r++) zxv_ay_event(snd_t0 + 1000u, r, 0);
    snd_on = 0;
}

static void snd_frame_start(void)
{
    uint32_t now = zxv_time_us();
    int32_t d = (int32_t)(snd_t0 - now);
    if (snd_on && d >= 12000 && d <= 80000) return;
    snd_on = 1;
    snd_t0 = now + SND_LEAD;
    uint32_t t = snd_t0 - ZXV_BEEP_LATENCY_US;  /* el AY, como lo tiene el CPC */
    for (int r = 0; r < 14; r += (r < 6 || r == 11) ? 2 : 1) psg_send(t, r);
}

static void snd_frame_end(int frame_t) { snd_t0 += (uint32_t)frame_t * 625u / 2496u; }

/* ------------------------------------------------------------------ */
/* El teclado y los mandos                                              */
/*                                                                      */
/* La matriz del CPC (10 filas de 8, 0 = pulsada) sale de las teclas    */
/* pulsadas de ZX-V (KEYMAP: un bit por código HID), por su sitio en el */
/* teclado; el mando 1 es el joystick 0 (fila 9) y el 2, el 1 (fila 6). */

static uint8_t kb_rows[16];
static uint8_t autokeys[10];          /* lo que se teclea solo (1 = pulsada) */

#define K(r, b) ((uint8_t)((r) << 4 | (b)))
static const uint8_t hid_cpc[][2] = {
    { 0x04, K(8, 5) }, { 0x05, K(6, 6) }, { 0x06, K(7, 6) }, { 0x07, K(7, 5) }, { 0x08, K(7, 2) },
    { 0x09, K(6, 5) }, { 0x0A, K(6, 4) }, { 0x0B, K(5, 4) }, { 0x0C, K(4, 3) }, { 0x0D, K(5, 5) },
    { 0x0E, K(4, 5) }, { 0x0F, K(4, 4) }, { 0x10, K(4, 6) }, { 0x11, K(5, 6) }, { 0x12, K(4, 2) },
    { 0x13, K(3, 3) }, { 0x14, K(8, 3) }, { 0x15, K(6, 2) }, { 0x16, K(7, 4) }, { 0x17, K(6, 3) },
    { 0x18, K(5, 2) }, { 0x19, K(6, 7) }, { 0x1A, K(7, 3) }, { 0x1B, K(7, 7) }, { 0x1C, K(5, 3) },
    { 0x1D, K(8, 7) },
    { 0x1E, K(8, 0) }, { 0x1F, K(8, 1) }, { 0x20, K(7, 1) }, { 0x21, K(7, 0) }, { 0x22, K(6, 1) },
    { 0x23, K(6, 0) }, { 0x24, K(5, 1) }, { 0x25, K(5, 0) }, { 0x26, K(4, 1) }, { 0x27, K(4, 0) },
    { 0x28, K(2, 2) },                           /* Intro: RETURN */
    { 0x29, K(8, 2) },                           /* Esc */
    { 0x2A, K(9, 7) },                           /* Retroceso: DEL */
    { 0x2B, K(8, 4) },                           /* Tab */
    { 0x2C, K(5, 7) },                           /* espacio */
    { 0x2D, K(3, 1) },                           /* - */
    { 0x2E, K(3, 0) },                           /* = : ^ */
    { 0x2F, K(3, 2) },                           /* [ : @ */
    { 0x30, K(2, 1) },                           /* ] : [ */
    { 0x31, K(2, 3) }, { 0x32, K(2, 3) },        /* \ y # : ] */
    { 0x33, K(3, 5) },                           /* ; : : */
    { 0x34, K(3, 4) },                           /* ' : ; */
    { 0x36, K(4, 7) }, { 0x37, K(3, 7) }, { 0x38, K(3, 6) },   /* , . / */
    { 0x64, K(2, 6) },                           /* la tecla de al lado de Z: \ */
    { 0x39, K(8, 6) },                           /* Bloq Mayús: CAPS LOCK */
    { 0x4F, K(0, 1) }, { 0x50, K(1, 0) }, { 0x51, K(0, 2) }, { 0x52, K(0, 0) },   /* cursores */
    { 0x4C, K(2, 0) },                           /* Supr: CLR */
    { 0x49, K(1, 1) }, { 0x4D, K(1, 1) },        /* Insert y Fin: COPY */
    { 0xE2, K(1, 1) }, { 0xE6, K(1, 1) },        /* Alt: COPY */
    { 0xE1, K(2, 5) }, { 0xE5, K(2, 5) },        /* Mayúsculas: SHIFT */
    { 0xE0, K(2, 7) }, { 0xE4, K(2, 7) },        /* Control: CONTROL */
    { 0x62, K(1, 7) }, { 0x59, K(1, 5) }, { 0x5A, K(1, 6) }, { 0x5B, K(0, 5) }, { 0x5C, K(2, 4) },
    { 0x5D, K(1, 4) }, { 0x5E, K(0, 4) }, { 0x5F, K(1, 2) }, { 0x60, K(1, 3) }, { 0x61, K(0, 3) },
    { 0x63, K(0, 7) }, { 0x58, K(0, 6) },        /* teclado numérico: f0-f9, f. y ENTER */
};

static void kb_update(void)
{
    uint8_t row[10];
    const volatile uint8_t *km = (const volatile uint8_t *)(uintptr_t)ZXV_I_KEYMAP;
    for (int r = 0; r < 10; r++) row[r] = (uint8_t)~autokeys[r];
    for (uint32_t i = 0; i < sizeof hid_cpc / sizeof hid_cpc[0]; i++) {
        int h = hid_cpc[i][0];
        if (km[h >> 3] & (1u << (h & 7))) row[hid_cpc[i][1] >> 4] &= (uint8_t)~(1u << (hid_cpc[i][1] & 15));
    }
    for (int j = 0; j < 2; j++) {
        uint16_t v = REG16(ZXV_I_JOY0 + 2u * (uint32_t)j);
        if (!(v & ZXV_JOY_CONNECTED)) continue;
        uint8_t m = 0;
        if (v & ZXV_JOY_UP) m |= 1;
        if (v & ZXV_JOY_DOWN) m |= 2;
        if (v & ZXV_JOY_LEFT) m |= 4;
        if (v & ZXV_JOY_RIGHT) m |= 8;
        if (v & ZXV_JOY_FIRE1) m |= 0x10;          /* el disparo de los de un botón: FIRE 2 */
        if (v & ZXV_JOY_FIRE2) m |= 0x20;
        if (v & ZXV_JOY_FIRE3) m |= 0x40;
        row[j ? 6 : 9] &= (uint8_t)~m;
    }
    /* Cada tecla, al menos 4 imágenes (80 ms) pulsada: hay programas que
       miran el teclado una vez cada pocas imágenes */
    static uint8_t held[10][8];
    for (int r = 0; r < 10; r++)
        for (int b = 0; b < 8; b++) {
            if (!(row[r] >> b & 1)) held[r][b] = 4;
            else if (held[r][b]) { held[r][b]--; row[r] &= (uint8_t)~(1u << b); }
        }
    for (int r = 0; r < 10; r++) kb_rows[r] = row[r];
    for (int r = 10; r < 16; r++) kb_rows[r] = 0xFF;
}

/* Teclear solo: cada tecla 3 imágenes pulsada y 3 suelta. '~' espera medio
   segundo; '"' y '|' van con SHIFT (2 y @). */
static const char *autotype;
static int auto_wait, auto_phase;

static int char_key(char c, int *shift)
{
    static const char *const keys = "ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890 \n.,:;-/@";
    static const uint8_t pos[] = {
        K(8, 5), K(6, 6), K(7, 6), K(7, 5), K(7, 2), K(6, 5), K(6, 4), K(5, 4), K(4, 3), K(5, 5),
        K(4, 5), K(4, 4), K(4, 6), K(5, 6), K(4, 2), K(3, 3), K(8, 3), K(6, 2), K(7, 4), K(6, 3),
        K(5, 2), K(6, 7), K(7, 3), K(7, 7), K(5, 3), K(8, 7),
        K(8, 0), K(8, 1), K(7, 1), K(7, 0), K(6, 1), K(6, 0), K(5, 1), K(5, 0), K(4, 1), K(4, 0),
        K(5, 7), K(2, 2), K(3, 7), K(4, 7), K(3, 5), K(3, 4), K(3, 1), K(3, 6), K(3, 2),
    };
    *shift = 0;
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c == '"') { *shift = 1; c = '2'; }
    if (c == '|') { *shift = 1; c = '@'; }
    for (int i = 0; keys[i]; i++) if (keys[i] == c) return pos[i];
    return -1;
}

static void autotype_step(void)
{
    if (!autotype) return;
    if (auto_wait > 0) { auto_wait--; return; }
    memset(autokeys, 0, sizeof autokeys);
    if (auto_phase) { auto_phase = 0; auto_wait = 3; if (!*autotype) autotype = 0; return; }
    if (!*autotype) { autotype = 0; return; }
    char c = *autotype++;
    if (c == '~') { auto_wait = 25; return; }
    int sh, k = char_key(c, &sh);
    if (k >= 0) autokeys[k >> 4] |= (uint8_t)(1u << (k & 15));
    if (sh) autokeys[2] |= 0x20;
    auto_phase = 1; auto_wait = 3;
}

static void autotype_start(const char *s, int delay) { autotype = s; auto_wait = delay; auto_phase = 0; memset(autokeys, 0, sizeof autokeys); }

/* ------------------------------------------------------------------ */
/* La cinta: .cdt (TZX)                                                 */
/*                                                                      */
/* Como en ZXV-Spectrum: al meterla se apunta dónde empieza cada bloque */
/* y un generador de pulsos la recorre (tape_seg: el nivel y cuántos T  */
/* dura, en T de 3,5 MHz como dice el formato, que aquí se pasan a los  */
/* de 4 MHz). La cinta anda mientras el motor del CPC (bit 4 del puerto */
/* C del PPI) está encendido, y el bit 7 del puerto B lee su nivel. Si  */
/* la ROM llama a CAS READ con un bloque de datos delante, se carga de  */
/* golpe (cas_trap).                                                    */

#define TMS      3500                            /* T de la cinta por milisegundo */
#define GDB_NP   8                               /* pulsos por símbolo, como mucho */

static int tape_f = -1, nblk, cur_blk;
static uint8_t tbuf[512];
static int tb_pos, tb_len;
static uint32_t tb_start, tb_next;
static int tape_play, tape_eot, motor;
static int tape_armed, arm_cnt;                 /* PLAY pulsado: un cargador lee la cinta */
static uint32_t arm_t;
static uint32_t tape_base, seg_end, seg_rem, seg_frac;
static int gl;                                   /* el nivel de la cinta */

static void tseek(uint32_t off)
{
    zxv_file_seek(tape_f, (int32_t)off, ZXV_SEEK_SET);
    tb_pos = tb_len = 0; tb_start = tb_next = off;
}
static int tget(void)
{
    if (tb_pos >= tb_len) {
        tb_start = tb_next;
        tb_len = zxv_file_read(tape_f, tbuf, sizeof tbuf);
        tb_pos = 0;
        if (tb_len <= 0) { tb_len = 0; return 0; }
        tb_next += (uint32_t)tb_len;
    }
    return tbuf[tb_pos++];
}
static uint32_t tpos(void) { return tb_start + (uint32_t)tb_pos; }
static uint32_t tget16(void) { uint32_t a = (uint32_t)tget(); return a | (uint32_t)tget() << 8; }
static uint32_t tget24(void) { uint32_t a = tget16(); return a | (uint32_t)tget() << 16; }
static uint32_t tget32(void) { uint32_t a = tget16(); return a | tget16() << 16; }
static int tat(uint32_t off) { tseek(off); return tget(); }

static uint32_t tzx_len(int id, uint32_t off)
{
    tseek(off + 1);
    switch (id) {
    case 0x10: tget16(); return 4 + tget16();
    case 0x11: tseek(off + 1 + 0x0F); return 0x12 + tget24();
    case 0x12: return 4;
    case 0x13: return 1 + 2 * (uint32_t)tget();
    case 0x14: tseek(off + 1 + 7); return 0x0A + tget24();
    case 0x15: tseek(off + 1 + 5); return 8 + tget24();
    case 0x20: case 0x23: case 0x24: return 2;
    case 0x21: case 0x30: return 1 + (uint32_t)tget();
    case 0x22: case 0x25: case 0x27: return 0;
    case 0x26: return 2 + 2 * tget16();
    case 0x28: case 0x32: return 2 + tget16();
    case 0x31: tget(); return 2 + (uint32_t)tget();
    case 0x33: return 1 + 3 * (uint32_t)tget();
    case 0x35: tseek(off + 1 + 0x10); return 0x14 + tget32();
    case 0x5A: return 9;
    default: return 4 + tget32();
    }
}

enum { G_START, G_PILOT, G_SYNC1, G_SYNC2, G_DATA, G_TONE, G_PULSES, G_DIRECT,
       G_CSW, G_GDB_P, G_GDB_D, G_ENDBLK, G_PAUSE, G_PAUSE2, G_NEXT, G_STOP, G_END };
static struct {
    int st;
    uint32_t pilot, npilot, sync1, sync2, zero, one, pause, left, last, len, tps;
    int bits, half;
    uint8_t byte;
    uint32_t csw_rate, csw_n;
    uint32_t totp, totd, rep;
    int npp, asp, npd, asd, nb, sym_i, sym_np;
    const uint16_t *sym_p;
    uint8_t sym_f;
} g;
static uint8_t gp_f[256], gd_f[256];
static uint16_t (*const gp_p)[GDB_NP] = (uint16_t (*)[GDB_NP])(uintptr_t)(T1 + 0x4C00);   /* 4 KB */
static uint16_t (*const gd_p)[GDB_NP] = (uint16_t (*)[GDB_NP])(uintptr_t)(T1 + 0x5C00);   /* 4 KB */
static int loop_start, loop_n, call_ret = -1, call_n, call_i;
static uint32_t call_off;

static void std_block(uint32_t len, int flag)
{
    g.pilot = 2168; g.npilot = flag < 128 ? 8063 : 3223;
    g.sync1 = 667; g.sync2 = 735; g.zero = 855; g.one = 1710;
    g.left = len; g.last = 8; g.bits = 0; g.half = 0;
    g.st = len ? G_PILOT : G_ENDBLK;
}

static void gdb_defs(uint8_t *f, uint16_t (*p)[GDB_NP], int n, int np)
{
    for (int i = 0; i < n; i++) {
        f[i] = (uint8_t)tget();
        for (int k = 0; k < np; k++) p[i][k] = (uint16_t)tget16();
        for (int k = np; k < GDB_NP; k++) p[i][k] = 0;
    }
}

static void blk_start(void)
{
    for (;;) {
        if (cur_blk < 0) cur_blk = 0;
        if (cur_blk >= nblk) { g.st = G_END; return; }
        uint32_t off = blk_off[cur_blk];
        int id = tat(off);
        switch (id) {
        case 0x10: {
            g.pause = tget16();
            uint32_t len = tget16();
            int flag = tget();
            tseek(off + 5);
            std_block(len, flag);
            return;
        }
        case 0x11:
            g.pilot = tget16(); g.sync1 = tget16(); g.sync2 = tget16();
            g.zero = tget16(); g.one = tget16(); g.npilot = tget16();
            g.last = (uint32_t)tget(); g.pause = tget16(); g.left = tget24();
            g.bits = 0; g.half = 0;
            g.st = g.left ? G_PILOT : G_ENDBLK;
            return;
        case 0x12: g.pilot = tget16(); g.npilot = tget16(); g.pause = 0; g.st = G_TONE; return;
        case 0x13: g.npilot = (uint32_t)tget(); g.pause = 0; g.st = G_PULSES; return;
        case 0x14:
            g.zero = tget16(); g.one = tget16(); g.last = (uint32_t)tget();
            g.pause = tget16(); g.left = tget24(); g.bits = 0; g.half = 0;
            g.st = g.left ? G_DATA : G_ENDBLK;
            return;
        case 0x15:
            g.tps = tget16(); g.pause = tget16(); g.last = (uint32_t)tget(); g.left = tget24();
            g.bits = 0;
            g.st = g.left && g.tps ? G_DIRECT : G_ENDBLK;
            return;
        case 0x18: {
            uint32_t len = tget32();
            g.pause = tget16(); g.csw_rate = tget24();
            int comp = tget();
            g.csw_n = tget32();
            if (comp == 1 && g.csw_rate && len >= 10) { g.left = len - 10; g.st = G_CSW; return; }
            g.st = g.pause ? G_PAUSE : G_NEXT;
            return;
        }
        case 0x19: {
            tget32();
            g.pause = tget16();
            g.totp = tget32(); g.npp = tget(); g.asp = tget(); if (!g.asp) g.asp = 256;
            g.totd = tget32(); g.npd = tget(); g.asd = tget(); if (!g.asd) g.asd = 256;
            if (g.npp > GDB_NP || g.npd > GDB_NP) { cur_blk++; continue; }
            if (g.totp) gdb_defs(gp_f, gp_p, g.asp, g.npp);
            g.nb = 1;
            while ((1 << g.nb) < g.asd) g.nb++;
            g.rep = 0; g.sym_np = 0; g.sym_i = 0;
            g.st = g.totp ? G_GDB_P : G_GDB_D;
            if (!g.totp && g.totd) gdb_defs(gd_f, gd_p, g.asd, g.npd);
            g.bits = 0;
            return;
        }
        case 0x20:
            g.pause = tget16();
            g.st = g.pause ? G_PAUSE : G_STOP;
            return;
        case 0x23: cur_blk += (int16_t)tget16(); continue;
        case 0x24: loop_n = (int)tget16(); cur_blk++; loop_start = cur_blk; continue;
        case 0x25: if (--loop_n > 0) cur_blk = loop_start; else cur_blk++; continue;
        case 0x26:
            call_n = (int)tget16(); call_i = 0; call_off = off + 3; call_ret = cur_blk + 1;
            if (!call_n) { cur_blk++; continue; }
            tseek(call_off); cur_blk += (int16_t)tget16();
            continue;
        case 0x27:
            if (call_ret < 0) { cur_blk++; continue; }
            if (++call_i < call_n) {
                int base = call_ret - 1;
                tseek(call_off + 2 * (uint32_t)call_i);
                cur_blk = base + (int16_t)tget16();
            } else { cur_blk = call_ret; call_ret = -1; }
            continue;
        case 0x2B: tget32(); gl = tget() ? 1 : 0; cur_blk++; continue;
        default: cur_blk++; continue;            /* 0x2A (parar en el 48K), texto... */
        }
    }
}

static uint32_t gdb_pulse(void)
{
    uint32_t d = g.sym_p[g.sym_i];
    if (g.sym_i == 0) {
        switch (g.sym_f & 3) {
        case 0: gl ^= 1; break;
        case 1: break;
        case 2: gl = 0; break;
        case 3: gl = 1; break;
        }
    } else gl ^= 1;
    g.sym_i++;
    if (g.sym_i >= g.sym_np || !g.sym_p[g.sym_i]) g.sym_np = 0;
    return d;
}
static void gdb_sym(const uint8_t *f, uint16_t (*p)[GDB_NP], int s, int np)
{
    g.sym_f = f[s]; g.sym_p = p[s]; g.sym_np = np; g.sym_i = 0;
    if (!np || !p[s][0]) g.sym_np = 0;
}

static uint32_t tape_seg(void)
{
    for (int guard = 0; guard < 4096; guard++) {
        switch (g.st) {
        case G_START: blk_start(); break;
        case G_PILOT:
            if (g.npilot && g.pilot) { g.npilot--; gl ^= 1; return g.pilot; }
            g.st = G_SYNC1; break;
        case G_SYNC1: g.st = G_SYNC2; if (g.sync1) { gl ^= 1; return g.sync1; } break;
        case G_SYNC2: g.st = G_DATA; if (g.sync2) { gl ^= 1; return g.sync2; } break;
        case G_DATA:
            if (g.half) { g.half = 0; if (g.len) { gl ^= 1; return g.len; } break; }
            if (!g.bits) {
                if (!g.left) { g.st = G_ENDBLK; break; }
                g.byte = (uint8_t)tget(); g.left--;
                g.bits = g.left ? 8 : (int)(g.last ? g.last : 8);
            }
            g.len = (g.byte & 0x80) ? g.one : g.zero;
            g.byte <<= 1; g.bits--; g.half = 1;
            if (!g.len) break;
            gl ^= 1; return g.len;
        case G_TONE:
            if (g.npilot && g.pilot) { g.npilot--; gl ^= 1; return g.pilot; }
            g.st = G_NEXT; break;
        case G_PULSES:
            while (g.npilot) { uint32_t d = tget16(); g.npilot--; if (d) { gl ^= 1; return d; } }
            g.st = G_NEXT; break;
        case G_DIRECT: {
            uint32_t d = 0;
            int lv = -1;
            for (;;) {
                if (!g.bits) {
                    if (!g.left) break;
                    g.byte = (uint8_t)tget(); g.left--;
                    g.bits = g.left ? 8 : (int)(g.last ? g.last : 8);
                }
                int b = g.byte >> 7;
                if (lv >= 0 && b != lv) break;
                lv = b; g.byte <<= 1; g.bits--; d += g.tps;
                if (d > 100000) break;
            }
            if (lv < 0) { g.st = G_ENDBLK; break; }
            gl = lv; return d;
        }
        case G_CSW: {
            if (!g.csw_n || !g.left) { g.st = G_ENDBLK; break; }
            uint32_t v = (uint32_t)tget(); g.left--; g.csw_n--;
            if (!v) { v = tget32(); g.left = g.left >= 4 ? g.left - 4 : 0; }
            uint32_t d = (uint32_t)(((uint64_t)v * 3500000u) / g.csw_rate);
            gl ^= 1;
            if (d) return d;
            break;
        }
        case G_GDB_P:
            if (g.sym_np) return gdb_pulse();
            if (g.rep) { g.rep--; gdb_sym(gp_f, gp_p, g.byte, g.npp); break; }
            if (!g.totp) {
                if (g.totd) gdb_defs(gd_f, gd_p, g.asd, g.npd);
                g.st = G_GDB_D; g.bits = 0; break;
            }
            g.totp--;
            g.byte = (uint8_t)tget(); g.rep = tget16();
            if (g.byte >= g.asp) g.rep = 0;
            break;
        case G_GDB_D:
            if (g.sym_np) return gdb_pulse();
            if (!g.totd) { g.st = G_ENDBLK; break; }
            {
                int s = 0;
                for (int i = 0; i < g.nb; i++) {
                    if (!g.bits) { g.len = (uint32_t)tget(); g.bits = 8; }
                    s = s << 1 | (int)((g.len >> 7) & 1);
                    g.len <<= 1; g.bits--;
                }
                g.totd--;
                if (s < g.asd) gdb_sym(gd_f, gd_p, s, g.npd);
            }
            break;
        case G_ENDBLK:
            if (g.pause) { g.st = G_PAUSE; break; }
            g.st = G_NEXT; break;
        case G_PAUSE:
            g.st = G_PAUSE2;
            gl ^= 1;
            return TMS;
        case G_PAUSE2:
            g.st = G_NEXT;
            gl = 0;
            if (g.pause > 1) return (g.pause - 1) * TMS;
            break;
        case G_NEXT: cur_blk++; g.st = G_START; break;
        case G_STOP: cur_blk++; g.st = G_START; return 0;
        case G_END: tape_eot = 1; return 0;
        }
    }
    return 0;
}

static uint32_t tape_now(void) { return tape_base + (uint32_t)z.cyc; }

/* Lo que dura d (en T de 3,5 MHz) en T de 4 MHz, sin perder los restos */
static uint32_t tape_scale(uint32_t d)
{
    uint64_t a = (uint64_t)d * 8u + seg_frac;
    seg_frac = (uint32_t)(a % 7u);
    return (uint32_t)(a / 7u);
}

static void tape_advance(uint32_t now)
{
    while ((int32_t)(now - seg_end) >= 0) {
        uint32_t d = tape_seg();
        if (!d) { tape_play = 0; seg_rem = 0; return; }   /* parada o final */
        seg_end += tape_scale(d);
    }
}

/* El bit 7 del puerto B */
static void tape_go(void);
static int tape_in(void)
{
    if (!tape_armed && motor) {                  /* ¿lecturas seguidas, como un cargador? */
        uint32_t now = tape_now();
        arm_cnt = now - arm_t < 1000u ? arm_cnt + 1 : 0;
        arm_t = now;
        if (arm_cnt >= 32) { tape_armed = 1; tape_go(); }
    }
    if (!tape_play) return gl;
    tape_advance(tape_now());
    return gl;
}

/* El motor (bit 4 del puerto C): la cinta anda o se para donde esté */
static void tape_go(void)
{
    if (tape_play || tape_eot || tape_f < 0 || !tape_armed) return;
    if (g.st == G_START && cur_blk >= nblk) return;
    tape_play = 1; seg_end = tape_now() + seg_rem;
}

static void tape_motor(int on)
{
    motor = on;
    if (tape_f < 0) return;
    uint32_t now = tape_now();
    if (on) tape_go();
    else if (tape_play) {
        tape_advance(now);
        seg_rem = tape_play ? seg_end - now : 0;
        tape_play = 0;
    }
}

static void tape_rewind(void)
{
    cur_blk = 0; g.st = G_START; gl = 0; tape_eot = 0; tape_play = 0; seg_rem = 0; seg_frac = 0;
    tape_armed = 0; arm_cnt = 0;
    loop_n = 0; call_ret = -1;
}

static void tape_eject(void)
{
    if (tape_f >= 0) zxv_file_close(tape_f);
    tape_f = -1; nblk = 0; tape_play = 0;
}

static const char *tape_insert(const char *name)
{
    tape_eject();
    tape_f = zxv_file_open(name, ZXV_O_READ);
    if (tape_f < 0) return "No se puede abrir";
    static const char sig[8] = "ZXTape!\x1A";
    tseek(0);
    for (int i = 0; i < 8; i++)
        if (tget() != (uint8_t)sig[i]) { tape_eject(); return "No es un CDT (TZX)"; }
    uint32_t off = 10;
    nblk = 0;
    for (;;) {
        if (nblk >= MAXBLK) break;
        tseek(off);
        tb_len = zxv_file_read(tape_f, tbuf, sizeof tbuf); tb_pos = 0;
        if (tb_len <= 0) break;
        tb_next += (uint32_t)tb_len;
        blk_off[nblk++] = off;
        off += 1 + tzx_len(tbuf[0], off);
    }
    if (!nblk) { tape_eject(); return "Cinta vacía"; }
    tape_rewind();
    return 0;
}

/* CAS READ de la ROM (lee un registro de la cinta: A = el byte de
   sincronismo, HL = dónde, DE = cuántos bytes) con la cinta delante de un
   bloque de datos: se copia de golpe. Un registro en la cinta es el byte de
   sincronismo, trozos de 256 bytes con 2 de CRC detrás cada uno y la cola.
   Los bloques de datos con otro sincronismo se saltan, como hace la ROM.
   Si delante no hay un bloque así (la cinta a medias de uno, o pulsos
   sueltos), devuelve 0 y la ROM lee los pulsos. */
static uint16_t cas_read_addr;               /* en la ROM (del bloque de saltos de la RAM) */

static int blk_data(int b, uint32_t *data, uint32_t *len)
{
    uint32_t off = blk_off[b];
    int t = tat(off);
    switch (t) {
    case 0x10: tseek(off + 3); *len = tget16(); *data = off + 5; return 1;
    case 0x11: tseek(off + 1 + 0x0F); *len = tget24(); *data = off + 1 + 0x12; return 1;
    case 0x14: tseek(off + 1 + 7); *len = tget24(); *data = off + 1 + 0x0A; return 1;
    case 0x20: case 0x21: case 0x22: case 0x2A: case 0x30: case 0x31: case 0x32:
    case 0x33: case 0x35: case 0x5A: return 0;   /* no suenan */
    default: return -1;
    }
}

static int cas_trap(void)
{
    /* La ROM enciende el motor y espera un poco antes de leer: si la cinta
       va por el tono guía o los datos de un bloque, se toma ese bloque
       entero; si ya ha acabado (la pausa de detrás), el siguiente */
    uint32_t keep = tpos(), data = 0, len = 0;
    int b = cur_blk;
    if (g.st == G_NEXT || g.st == G_ENDBLK || g.st == G_PAUSE || g.st == G_PAUSE2 || g.st == G_STOP) b++;
    else if (g.st != G_START && g.st != G_PILOT && g.st != G_SYNC1 && g.st != G_SYNC2 && g.st != G_DATA) return 0;
    uint32_t want = (uint32_t)(z.D << 8 | z.E);
    uint32_t need = 1 + ((want + 255) / 256) * 258;
    for (; b < nblk; b++) {
        int k = blk_data(b, &data, &len);
        if (k < 0) { tseek(keep); return 0; }
        if (!k || len < need) continue;
        tseek(data);
        if (tget() == z.A) break;
    }
    if (b >= nblk) { tseek(keep); return 0; }
    uint16_t hl = (uint16_t)(z.H << 8 | z.L);
    for (uint32_t done = 0; done < want; ) {
        uint32_t n = want - done > 256 ? 256 : want - done;
        for (uint32_t i = 0; i < 256; i++) {
            uint8_t v = (uint8_t)tget();
            if (i < n) wr((uint16_t)(hl + done + i), v);
        }
        tget(); tget();                          /* el CRC */
        done += n;
    }
    z.F |= F_C;                                  /* bien */
    z.PC = (uint16_t)(rd(z.SP) | rd((uint16_t)(z.SP + 1)) << 8);      /* RET */
    z.SP = (uint16_t)(z.SP + 2);
    cur_blk = b + 1; g.st = G_START; gl = 0; seg_rem = 0; seg_frac = 0;
    tape_play = 0; tape_armed = 1;
    if (motor) tape_go();
    return 1;
}

/* ------------------------------------------------------------------ */
/* El disco: el FDC uPD765 y los .dsk                                   */
/*                                                                      */
/* Solo la unidad A (la B no está). El .dsk se queda abierto: al buscar */
/* una pista se lee su cabecera (los sectores que tiene y su tamaño) y  */
/* los datos se leen y se escriben en el fichero según hacen falta. Sin */
/* tiempos: el FDC siempre está listo para el byte siguiente. Como el   */
/* CPC no conecta la señal TC, una lectura acaba siempre con "fin de    */
/* cilindro" (ST0 = 0x40, ST1 = 0x80), que AMSDOS da por buena.         */
/*                                                                      */
/* Lo de las protecciones: los sectores de la pista se buscan desde     */
/* donde va la cabeza (si hay dos con el mismo número, sale uno y luego */
/* el otro), los tamaños y las marcas de error o de borrado salen del   */
/* .dsk, y los sectores débiles (en un .dsk extendido, varias copias de */
/* los datos seguidas) dan una copia distinta cada vez. Formatear una   */
/* pista la escribe en el fichero; si no cabe donde estaba, el .dsk se  */
/* pasa a extendido y, si hace falta, se reescribe entero.              */

static int dsk_f = -1, dsk_ext, dsk_tracks, dsk_sides, dsk_wp;
static uint32_t dsk_toff[2 * 84];
static uint16_t dsk_tsz[2 * 84];      /* (de 256 en 256 hasta 65280: cabe) */  /* dónde está cada pista y cuánto ocupa */
static uint32_t dsk_end;                         /* el final de lo que ocupan las pistas */
static char dsk_path[128];
static uint8_t trk[256];                         /* la cabecera de la pista */
static int trk_key = -1, trk_nsec;
static uint32_t sec_off[29], sec_len[29], trk_off;

static int dsk_track(int c, int h)
{
    int key = c * 2 + h;
    if (key == trk_key) return trk_nsec;
    trk_key = key; trk_nsec = 0;
    if (dsk_f < 0 || c >= dsk_tracks || h >= dsk_sides) return 0;
    uint32_t off = dsk_toff[c * dsk_sides + h];
    if (!off) return 0;
    zxv_file_seek(dsk_f, (int32_t)off, ZXV_SEEK_SET);
    if (zxv_file_read(dsk_f, trk, 256) != 256) return 0;
    if (trk[0] != 'T' || trk[1] != 'r') return 0;
    int n = trk[0x15];
    if (n > 29) n = 29;
    uint32_t p = off + 0x100;
    for (int i = 0; i < n; i++) {
        const uint8_t *s = trk + 0x18 + 8 * i;
        uint32_t len = dsk_ext ? (uint32_t)(s[6] | s[7] << 8) : 128u << (trk[0x14] & 7);
        sec_off[i] = p; sec_len[i] = len;
        p += len;
    }
    trk_off = off;
    trk_nsec = n;
    return n;
}

static void fbuf_flush(void);
static void fbuf_drop(void);

static void dsk_eject(void)
{
    if (dsk_f >= 0) { fbuf_flush(); zxv_file_close(dsk_f); }
    dsk_f = -1; trk_key = -1;
    fbuf_drop();
}

/* Lee la cabecera del .dsk abierto: el tipo y dónde está cada pista */
COLD static const char *dsk_parse(void)
{
    uint8_t h[256];
    zxv_file_seek(dsk_f, 0, ZXV_SEEK_SET);
    if (zxv_file_read(dsk_f, h, 256) != 256) return "DSK: muy corto";
    if (h[0] == 'E' && h[1] == 'X' && h[2] == 'T') dsk_ext = 1;
    else if (h[0] == 'M' && h[1] == 'V') dsk_ext = 0;
    else return "No es un DSK";
    dsk_tracks = h[0x30]; dsk_sides = h[0x31];
    if (dsk_tracks > 84) dsk_tracks = 84;
    if (dsk_sides < 1) dsk_sides = 1;
    if (dsk_sides > 2) dsk_sides = 2;
    uint32_t off = 0x100;
    for (int i = 0; i < dsk_tracks * dsk_sides; i++) {
        uint32_t sz = dsk_ext ? (uint32_t)h[0x34 + i] << 8 : (uint32_t)(h[0x32] | h[0x33] << 8);
        dsk_toff[i] = sz ? off : 0;
        dsk_tsz[i] = (uint16_t)sz;
        off += sz;
    }
    dsk_end = off;
    trk_key = -1;
    return 0;
}

static const char *dsk_insert(const char *name)
{
    dsk_eject();
    dsk_wp = 0;
    dsk_path[0] = 0;
    if (zxv_dir_current(dsk_path, 96) < 0) dsk_path[0] = 0;
    int l = 0;
    while (dsk_path[l]) l++;
    if (l && dsk_path[l - 1] != '/') dsk_path[l++] = '/';
    for (const char *q = name; *q && l < 127; q++) dsk_path[l++] = *q;
    dsk_path[l] = 0;
    dsk_f = zxv_file_open(dsk_path, ZXV_O_READ | ZXV_O_WRITE);
    if (dsk_f < 0) { dsk_wp = 1; dsk_f = zxv_file_open(dsk_path, ZXV_O_READ); }
    if (dsk_f < 0) return "No se puede abrir";
    const char *e = dsk_parse();
    if (e) dsk_eject();
    return e;
}

/* La cabecera de un .dsk extendido con estas pistas (tamaños sz[t * sides + s]) */
static void ext_header(uint8_t *h, int ntr, int nsd, const uint16_t *sz)
{
    static const char sig[] = "EXTENDED CPC DSK File\r\nDisk-Info\r\nZXV-AmstradCPC";
    memset(h, 0, 256);
    for (int i = 0; i < 48; i++) h[i] = (uint8_t)sig[i];
    h[0x30] = (uint8_t)ntr; h[0x31] = (uint8_t)nsd;
    for (int i = 0; i < ntr * nsd; i++) h[0x34 + i] = (uint8_t)(sz[i] >> 8);
}

/* Un .dsk normal pasa a extendido sin moverse nada: la cabecera y el largo
   de cada sector en las de las pistas */
COLD static int dsk_to_ext(void)
{
    uint8_t h[256];
    for (int i = 0; i < dsk_tracks * dsk_sides; i++) {
        if (!dsk_toff[i]) continue;
        zxv_file_seek(dsk_f, (int32_t)dsk_toff[i], ZXV_SEEK_SET);
        if (zxv_file_read(dsk_f, h, 256) != 256) return 0;
        uint32_t len = 128u << (h[0x14] & 7);
        for (int k = 0; k < h[0x15] && k < 29; k++) { h[0x18 + 8 * k + 6] = (uint8_t)len; h[0x18 + 8 * k + 7] = (uint8_t)(len >> 8); }
        zxv_file_seek(dsk_f, (int32_t)dsk_toff[i], ZXV_SEEK_SET);
        zxv_file_write(dsk_f, h, 256);
    }
    ext_header(h, dsk_tracks, dsk_sides, dsk_tsz);
    zxv_file_seek(dsk_f, 0, ZXV_SEEK_SET);
    zxv_file_write(dsk_f, h, 256);
    dsk_ext = 1;
    trk_key = -1;
    return 1;
}

/* Que la pista (c, h) tenga sitio para sz bytes: donde está, al final del
   fichero o reescribiéndolo entero. Devuelve dónde va, o 0 */
static uint8_t cp_buf[512];
COLD static uint32_t dsk_room(int c, int h, uint32_t sz)
{
    fbuf_flush(); fbuf_drop();
    if (!dsk_ext && !dsk_to_ext()) return 0;
    int ntr = c >= dsk_tracks ? c + 1 : dsk_tracks, nsd = h >= dsk_sides ? h + 1 : dsk_sides;
    if (ntr > 84) return 0;
    if (nsd == dsk_sides) {
        int k = c * nsd + h;
        if (c < dsk_tracks && dsk_toff[k] && dsk_tsz[k] >= sz) return dsk_toff[k];
        int last = 1;                            /* ¿es la última del fichero? */
        for (int i = k + 1; i < dsk_tracks * dsk_sides; i++) if (dsk_tsz[i]) last = 0;
        if (last) {
            uint32_t off = c < dsk_tracks && dsk_toff[k] ? dsk_toff[k] : dsk_end;
            uint16_t nsz[2 * 84];
            for (int i = 0; i < ntr * nsd; i++) nsz[i] = i < dsk_tracks * dsk_sides ? dsk_tsz[i] : 0;
            nsz[k] = (uint16_t)sz;
            uint8_t hd[256];
            ext_header(hd, ntr, nsd, nsz);
            zxv_file_seek(dsk_f, 0, ZXV_SEEK_SET);
            zxv_file_write(dsk_f, hd, 256);
            dsk_parse();
            (void)off;
            return dsk_toff[k];
        }
    }
    /* Reescribirlo entero en otro fichero, con la pista nueva vacía */
    uint16_t nsz[2 * 84];
    for (int t = 0; t < ntr; t++)
        for (int sd = 0; sd < nsd; sd++)
            nsz[t * nsd + sd] = t < dsk_tracks && sd < dsk_sides ? dsk_tsz[t * dsk_sides + sd] : 0;
    nsz[c * nsd + h] = sz;
    char tmp[136];
    int l = 0, sl = 0;
    while (dsk_path[l]) { if (dsk_path[l] == '/') sl = l + 1; tmp[l] = dsk_path[l]; l++; }
    const char *tn = "cpcdsk.tmp";
    for (l = sl; *tn; tn++) tmp[l++] = *tn;
    tmp[l] = 0;
    int f = zxv_file_open(tmp, ZXV_O_WRITE | ZXV_O_CREATE | ZXV_O_TRUNC);
    if (f < 0) return 0;
    uint8_t hd[256];
    ext_header(hd, ntr, nsd, nsz);
    zxv_file_write(f, hd, 256);
    uint32_t pos = 256, where = 0;
    for (int t = 0; t < ntr; t++)
        for (int sd = 0; sd < nsd; sd++) {
            uint32_t n = nsz[t * nsd + sd];
            if (t == c && sd == h) {
                where = pos;
                memset(cp_buf, 0, sizeof cp_buf);
                for (uint32_t d = 0; d < n; d += 256) zxv_file_write(f, cp_buf, 256);
            } else if (n) {
                uint32_t src = dsk_toff[t * dsk_sides + sd];
                for (uint32_t d = 0; d < n; d += sizeof cp_buf) {
                    uint32_t m = n - d > sizeof cp_buf ? sizeof cp_buf : n - d;
                    zxv_file_seek(dsk_f, (int32_t)(src + d), ZXV_SEEK_SET);
                    int r = zxv_file_read(dsk_f, cp_buf, m);
                    if (r < (int)m) memset(cp_buf + (r > 0 ? r : 0), 0, m - (uint32_t)(r > 0 ? r : 0));
                    zxv_file_write(f, cp_buf, m);
                }
            }
            pos += n;
        }
    zxv_file_close(f);
    zxv_file_close(dsk_f);
    dsk_f = -1;
    if (zxv_file_remove(dsk_path) < 0 || zxv_file_rename(tmp, dsk_path) < 0) return 0;
    dsk_f = zxv_file_open(dsk_path, ZXV_O_READ | ZXV_O_WRITE);
    if (dsk_f < 0 || dsk_parse()) { dsk_f = -1; return 0; }
    return where;
}

/* FORMAT: la pista (c, h) con nsec sectores de tamaño n, ids[4 * i] = C H R N
   de cada uno, llenos de fill */
COLD static int dsk_format(int c, int h, int n, int nsec, int gap, int fill, const uint8_t *ids)
{
    if (nsec > 29) nsec = 29;
    uint32_t len = 128u << (n > 6 ? 6 : n);
    uint32_t sz = (256 + (uint32_t)nsec * len + 255) & ~255u;
    uint32_t off = dsk_room(c, h, sz);
    if (!off) return 0;
    uint8_t *t = cp_buf;
    static const char ti[] = "Track-Info\r\n";
    memset(t, 0, 256);
    for (int i = 0; i < 12; i++) t[i] = (uint8_t)ti[i];
    t[0x10] = (uint8_t)c; t[0x11] = (uint8_t)h; t[0x14] = (uint8_t)n; t[0x15] = (uint8_t)nsec;
    t[0x16] = (uint8_t)gap; t[0x17] = (uint8_t)fill;
    for (int i = 0; i < nsec; i++) {
        uint8_t *e = t + 0x18 + 8 * i;
        e[0] = ids[4 * i]; e[1] = ids[4 * i + 1]; e[2] = ids[4 * i + 2]; e[3] = ids[4 * i + 3];
        e[6] = (uint8_t)len; e[7] = (uint8_t)(len >> 8);
    }
    zxv_file_seek(dsk_f, (int32_t)off, ZXV_SEEK_SET);
    zxv_file_write(dsk_f, t, 256);
    memset(t, fill, 256);
    for (uint32_t d = 256; d < sz; d += 256) zxv_file_write(dsk_f, t, 256);
    trk_key = -1;
    return 1;
}

static struct {
    int phase;                       /* 0 orden, 1 datos al CPU, 2 datos del CPU, 3 resultado */
    uint8_t cmd[9], res[7];
    int ncmd, cmdlen, nres, reslen;
    int pcn, seek_int;
    uint8_t st0_int;
    int hu, mt_sk, op;               /* la orden en curso */
    uint8_t C, H, R, N, EOT;
    uint32_t xoff, xleft, xstored;   /* el sector en curso: dónde, lo que falta, lo que hay en el fichero */
    int xsec, idx, count;            /* idx: el sector que pasa por la cabeza */
    uint8_t st1, st2;
    int nfmt;                        /* FORMAT: los bytes de los ids que van llegando */
    uint8_t fmt[29 * 4];
} fdc;
static uint32_t weak_ctr;
static uint8_t fbuf[512];
static uint32_t fbuf_off = 0xFFFFFFFFu;
static int fbuf_len, fbuf_dirty;

static void fbuf_drop(void) { fbuf_off = 0xFFFFFFFFu; fbuf_len = 0; }

static void fbuf_flush(void)
{
    if (!fbuf_dirty) return;
    zxv_file_seek(dsk_f, (int32_t)fbuf_off, ZXV_SEEK_SET);
    zxv_file_write(dsk_f, fbuf, (uint32_t)fbuf_len);
    fbuf_dirty = 0;
}

/* El byte off del fichero, por el búfer */
static uint8_t *fbyte(uint32_t off, int writing)
{
    if (off < fbuf_off || off >= fbuf_off + (uint32_t)fbuf_len) {
        fbuf_flush();
        fbuf_off = off;
        zxv_file_seek(dsk_f, (int32_t)off, ZXV_SEEK_SET);
        fbuf_len = zxv_file_read(dsk_f, fbuf, sizeof fbuf);
        if (fbuf_len <= 0) fbuf_len = 0;
        if (!fbuf_len) { fbuf_len = 1; fbuf[0] = 0; if (!writing) fbuf_off = 0xFFFFFFFFu; }
    }
    if (writing) fbuf_dirty = 1;
    return fbuf + (off - fbuf_off);
}

static void fdc_result(uint8_t st0, uint8_t st1, uint8_t st2)
{
    fbuf_flush();
    fdc.res[0] = st0; fdc.res[1] = st1; fdc.res[2] = st2;
    fdc.res[3] = fdc.C; fdc.res[4] = fdc.H; fdc.res[5] = fdc.R; fdc.res[6] = fdc.N;
    fdc.reslen = 7; fdc.nres = 0; fdc.phase = 3;
#ifdef TRACE
    {   /* las órdenes del FDC, en blk_off[1024...] (vuelta a empezar) */
        static uint32_t n;
        uint32_t *q = blk_off + 1024 + (n % 500) * 2; n++;
        q[0] = 0x80000000u | (uint32_t)fdc.cmd[0] << 16 | (uint32_t)fdc.hu << 8 | (uint32_t)fdc.pcn;
        q[1] = (uint32_t)st0 << 24 | (uint32_t)st1 << 16 | (uint32_t)st2 << 8 | fdc.R;
        blk_off[1023] = n;
    }
#endif
}

static void fdc_short(int n, uint8_t a, uint8_t b)
{
    fdc.res[0] = a; fdc.res[1] = b; fdc.reslen = n; fdc.nres = 0; fdc.phase = 3;
}

static int drive_ready(void) { return (fdc.hu & 1) == 0 && dsk_f >= 0; }

/* Busca el sector R en la pista (desde el que pasa por la cabeza) y prepara
   su transferencia; 0 si no está */
static int fdc_find(void)
{
    int n = dsk_track(fdc.pcn, (fdc.hu >> 2) & 1);
    for (int j = 0; j < n; j++) {
        int i = fdc.op == 2 ? fdc.xsec : (fdc.idx + j) % n;
        if (fdc.op == 2 && i >= n) return 0;
        const uint8_t *s = trk + 0x18 + 8 * i;
        if (fdc.op != 2 && (s[0] != fdc.C || s[1] != fdc.H || s[2] != fdc.R || s[3] != fdc.N)) continue;
        fdc.xsec = i;
        fdc.idx = (i + 1) % n;
        fdc.xoff = sec_off[i];
        fdc.xleft = fdc.N ? 128u << (fdc.N > 6 ? 6 : fdc.N) : fdc.cmd[8];
        fdc.xstored = sec_len[i];
        uint32_t real = 128u << (s[3] > 6 ? 6 : s[3]);
        if (dsk_ext && fdc.xstored > real && fdc.xstored % real == 0) {   /* sector débil: una de las copias */
            uint32_t k = weak_ctr++ % (fdc.xstored / real);
            fdc.xoff += k * real; fdc.xstored = real;
        }
        fdc.st1 = s[4] & 0x25; fdc.st2 = s[5] & 0x61;
        if (fdc.op == 0x05 || fdc.op == 0x09) {  /* escribir: la marca de datos borrados */
            uint8_t m = (uint8_t)((s[5] & ~0x40) | (fdc.op == 0x09 ? 0x40 : 0));
            if (m != s[5]) {
                trk[0x18 + 8 * i + 5] = m;
                fbuf_flush(); fbuf_drop();
                zxv_file_seek(dsk_f, (int32_t)(trk_off + 0x18 + 8 * (uint32_t)i + 5), ZXV_SEEK_SET);
                zxv_file_write(dsk_f, &m, 1);
            }
            fdc.st1 = 0; fdc.st2 = 0;
        }
        return 1;
    }
    return 0;
}

/* Al acabar un sector: el siguiente, o el resultado */
static void fdc_next(void)
{
    uint8_t st0 = (uint8_t)(fdc.hu & 7);
    if (fdc.st1 & 0x20 || fdc.st2 & 0x20) { fdc_result(st0 | 0x40, fdc.st1, fdc.st2); return; }
    if (fdc.op == 2) {
        fdc.xsec++;
        if (++fdc.count >= fdc.EOT || fdc.xsec >= trk_nsec) { fdc_result(st0 | 0x40, 0x80, 0); return; }
    } else {
        if (fdc.R == fdc.EOT) { fdc_result(st0 | 0x40, 0x80, fdc.st2 & 0x40); return; }
        fdc.R++;
    }
    if (!fdc_find()) { fdc_result(st0 | 0x40, 0x04, 0); return; }
    if ((fdc.op == 6 && (fdc.st2 & 0x40)) || (fdc.op == 0x0C && !(fdc.st2 & 0x40))) {
        fdc.st2 |= 0x40;                         /* la marca que no es: se para tras este */
        if (fdc.mt_sk & 0x20) { fdc_next(); return; }
        fdc.EOT = fdc.R;
    }
}

static void fdc_start(void)
{
    uint8_t c = fdc.cmd[0];
    fdc.op = c & 0x1F;
    fdc.mt_sk = c & 0xE0;
    fdc.hu = fdc.cmd[1] & 7;
    uint8_t st0 = (uint8_t)(fdc.hu & 7);
    switch (fdc.op) {
    case 0x03: fdc.phase = 0; break;             /* SPECIFY */
    case 0x04: {                                 /* SENSE DRIVE STATUS */
        uint8_t st3 = (uint8_t)(fdc.hu & 7);
        if (drive_ready()) { st3 |= 0x20; if (dsk_wp) st3 |= 0x40; if (dsk_sides > 1) st3 |= 0x08; }
        if (!(fdc.hu & 1) && fdc.pcn == 0) st3 |= 0x10;
        fdc_short(1, st3, 0);
        break;
    }
    case 0x07:                                   /* RECALIBRATE */
    case 0x0F:                                   /* SEEK */
        if (fdc.hu & 1) fdc.st0_int = (uint8_t)(0x68 | (fdc.hu & 3));
        else {
            fdc.pcn = fdc.op == 0x07 ? 0 : fdc.cmd[2];
            fdc.st0_int = (uint8_t)(0x20 | (fdc.hu & 3) | (dsk_f < 0 ? 0x48 : 0));
        }
        fdc.seek_int = 1;
        fdc.phase = 0;
        break;
    case 0x08:                                   /* SENSE INTERRUPT STATUS */
        if (fdc.seek_int) { fdc.seek_int = 0; fdc_short(2, fdc.st0_int, (uint8_t)fdc.pcn); }
        else fdc_short(1, 0x80, 0);
        break;
    case 0x0A: {                                 /* READ ID */
        fdc.C = fdc.H = fdc.R = fdc.N = 0;
        if (!drive_ready()) { fdc_result(st0 | 0x48, 0, 0); break; }
        int n = dsk_track(fdc.pcn, (fdc.hu >> 2) & 1);
        if (!n) { fdc_result(st0 | 0x40, 0x01, 0); break; }
        const uint8_t *s = trk + 0x18 + 8 * (fdc.idx % n);
        fdc.idx = (fdc.idx + 1) % n;
        fdc.C = s[0]; fdc.H = s[1]; fdc.R = s[2]; fdc.N = s[3];
        fdc_result(st0, 0, 0);
        break;
    }
    case 0x02: case 0x05: case 0x06: case 0x09: case 0x0C: {   /* leer y escribir */
        fdc.C = fdc.cmd[2]; fdc.H = fdc.cmd[3]; fdc.R = fdc.cmd[4]; fdc.N = fdc.cmd[5]; fdc.EOT = fdc.cmd[6];
        if (!drive_ready()) { fdc_result(st0 | 0x48, 0, 0); break; }
        int writing = fdc.op == 0x05 || fdc.op == 0x09;
        if (writing && dsk_wp) { fdc_result(st0 | 0x40, 0x02, 0); break; }
        fdc.xsec = 0; fdc.count = 0;
        if (!fdc_find()) { fdc_result(st0 | 0x40, dsk_track(fdc.pcn, (fdc.hu >> 2) & 1) ? 0x04 : 0x01, 0); break; }
        if ((fdc.op == 6 && (fdc.st2 & 0x40)) || (fdc.op == 0x0C && !(fdc.st2 & 0x40))) {
            fdc.st2 |= 0x40;
            if (fdc.mt_sk & 0x20) { fdc.xleft = 0; fdc.phase = 1; fdc_next(); if (fdc.phase == 3) break; }
            else fdc.EOT = fdc.R;
        }
        fdc.phase = writing ? 2 : 1;
        break;
    }
    case 0x0D:                                   /* FORMAT: llegan los ids de los sectores */
        fdc.C = fdc.H = fdc.R = 0; fdc.N = fdc.cmd[2];
        if (!drive_ready()) { fdc_result(st0 | 0x48, 0, 0); break; }
        if (dsk_wp) { fdc_result(st0 | 0x40, 0x02, 0); break; }
        fdc.nfmt = 0;
        if (!fdc.cmd[3]) { fdc_result(st0, 0, 0); break; }
        fdc.phase = 2;
        break;
    default: fdc_short(1, 0x80, 0); break;       /* orden no válida */
    }
}

static const uint8_t fdc_len[32] = { 1, 1, 9, 3, 2, 9, 9, 2, 1, 9, 2, 1, 9, 6, 1, 3,
                                     1, 9, 1, 1, 1, 1, 1, 1, 1, 9, 1, 1, 1, 9, 1, 1 };

static uint8_t fdc_status(void)
{
    switch (fdc.phase) {
    case 1: return 0xF0;
    case 2: return 0xB0;
    case 3: return 0xD0;
    default: return (uint8_t)(0x80 | (fdc.ncmd ? 0x10 : 0));
    }
}

static uint8_t fdc_read(void)
{
    if (fdc.phase == 1) {
        uint8_t v = 0;
        if (fdc.xleft) {
            if (fdc.xstored) { v = *fbyte(fdc.xoff, 0); fdc.xoff++; fdc.xstored--; }
            if (!--fdc.xleft) fdc_next();
        } else fdc_next();
        return v;
    }
    if (fdc.phase == 3) {
        uint8_t v = fdc.res[fdc.nres++];
        if (fdc.nres >= fdc.reslen) fdc.phase = 0;
        return v;
    }
    return 0xFF;
}

static void fdc_write(uint8_t v)
{
    if (fdc.phase == 0) {
        if (!fdc.ncmd) fdc.cmdlen = fdc_len[v & 0x1F];
        fdc.cmd[fdc.ncmd++] = v;
        if (fdc.ncmd >= fdc.cmdlen) { fdc.ncmd = 0; fdc_start(); }
    } else if (fdc.phase == 2 && fdc.op == 0x0D) {
        if (fdc.nfmt < (int)sizeof fdc.fmt) fdc.fmt[fdc.nfmt] = v;
        fdc.nfmt++;
        if (fdc.nfmt >= 4 * fdc.cmd[3]) {
            uint8_t st0 = (uint8_t)(fdc.hu & 7);
            int ok = dsk_format(fdc.pcn, (fdc.hu >> 2) & 1, fdc.cmd[2], fdc.cmd[3], fdc.cmd[4], fdc.cmd[5], fdc.fmt);
            fdc_result(ok ? st0 : st0 | 0x40, ok ? 0 : 0x02, 0);
        }
    } else if (fdc.phase == 2) {
        if (fdc.xleft) {
            if (fdc.xstored) { *fbyte(fdc.xoff, 1) = v; fdc.xoff++; fdc.xstored--; }
            if (!--fdc.xleft) fdc_next();
        }
    }
}

static void fdc_reset(void)
{
    fbuf_flush();
    memset(&fdc, 0, sizeof fdc);
    fbuf_off = 0xFFFFFFFFu; fbuf_len = 0;
}

/* El fichero con que arrancar un disco: DISC o DISK, o el primer .BAS, o el
   primer .BIN, o el primero; nada si no tiene ficheros (CP/M). El catálogo
   está en los sectores 0xC1-0xC4 de la pista 0 (formato de datos) o en los
   0x41-0x44 de la 2 (formato de sistema). */
static char boot_name[16];

static int dsk_boot_file(void)
{
    int best = -1, c = 0, base = 0xC1;
    char nm[12];
    boot_name[0] = 0;
    int n = dsk_track(0, 0);
    if (n && (trk[0x18 + 2] & 0xC0) == 0x40) { c = 2; base = 0x41; }
    for (int s = 0; s < 4; s++) {
        n = dsk_track(c, 0);
        int i;
        for (i = 0; i < n; i++) if (trk[0x18 + 8 * i + 2] == base + s) break;
        if (i >= n) continue;
        for (int e = 0; e < 16; e++) {
            uint32_t o = sec_off[i] + (uint32_t)e * 32;
            if (*fbyte(o, 0) != 0) continue;     /* usuario 0, y no borrado */
            if (*fbyte(o + 12, 0) != 0) continue; /* la primera parte */
            for (int k = 0; k < 11; k++) nm[k] = (char)(*fbyte(o + 1 + (uint32_t)k, 0) & 0x7F);
            int pri = 4;
            if ((nm[0] == 'D' && nm[1] == 'I' && nm[2] == 'S' && (nm[3] == 'C' || nm[3] == 'K') && nm[4] == ' ')) pri = 0;
            else if (nm[8] == 'B' && nm[9] == 'A' && nm[10] == 'S') pri = 1;
            else if (nm[8] == ' ') pri = 2;
            else if (nm[8] == 'B' && nm[9] == 'I' && nm[10] == 'N') pri = 3;
            if (best < 0 || pri < best) {
                best = pri;
                int l = 0;
                for (int k = 0; k < 8 && nm[k] != ' '; k++) boot_name[l++] = nm[k];
                if (pri == 4) { boot_name[l++] = '.'; for (int k = 8; k < 11 && nm[k] != ' '; k++) boot_name[l++] = nm[k]; }
                boot_name[l] = 0;
            }
        }
    }
    trk_key = -1;
    return best >= 0;
}

/* ------------------------------------------------------------------ */
/* Pantalla                                                             */
/*                                                                      */
/* La pantalla es la del monitor: cada línea del CRTC se dibuja cuando   */
/* acaba (con la paleta, el modo y la memoria de ese momento) en una    */
/* fila de la página de ZX-V, de 512 puntos de 4 bits. Hay dos ventanas: */
/* la normal, 40 caracteres y 200 líneas (las de la pantalla del CPC),   */
/* y la de overscan, 48 caracteres y 272 líneas (todo lo que enseña un   */
/* monitor), que se pone sola cuando el CRTC enseña algo fuera de la     */
/* normal y se quita cuando lleva un segundo sin hacerlo. La tabla por    */
/* línea de ZX-V estira las filas a las 384 líneas de dentro, y su borde */
/* (el de fuera) lleva el color del borde del CPC en cada línea.         */
/*                                                                      */
/* De ancho, en la ventana normal 5 bytes son 32 puntos (4 palabras) y en */
/* la de overscan 3 bytes son 16 (2 palabras): tb0..tb4 y ot0..ot2      */
/* [modo][byte] son lo que pone cada byte en sus palabras. En los modos  */
/* 0 y 1 cada punto de ZX-V toma el del CPC que tiene debajo de su       */
/* centro, y el valor es la pluma; en el modo 2 son 1 (pluma 1), 2       */
/* (pluma 0) o 3 (las dos: el color mezcla).                            */
/*                                                                      */
/* Las paletas: cada línea pide unos colores en unos huecos (modo 0: las */
/* 16 plumas en 0-15; modo 1: las 4 en 0-3 y el borde en 15; modo 2: la  */
/* 1, la 0 y la mezcla en 1-3 y el borde en 15) y se queda con una de las */
/* 4 paletas de ZX-V que los tenga o que tenga sitio para ellos. Si un   */
/* color cambia a media línea, la línea se parte en trozos y los puntos  */
/* de cada trozo se cambian a los huecos de sus colores.                 */

static uint32_t tb1[3][256][2], tb2[3][256][2], tb3[3][256][2];
static uint32_t (*const tb0)[256] = (uint32_t (*)[256])(uintptr_t)(T0 + 0x6000);   /* 3 KB */
static uint32_t (*const tb4)[256] = (uint32_t (*)[256])(uintptr_t)(T1 + 0x4000);   /* 3 KB */
static uint32_t ot0[3][256], ot1[3][256][2], ot2[3][256];
static uint16_t hw565[32];
static const char hwrgb[32][4] = {
    "111", "111", "021", "221", "001", "201", "011", "211", "201", "221", "220", "222", "200", "202", "210", "212",
    "001", "021", "020", "022", "000", "002", "010", "012", "101", "121", "120", "122", "100", "102", "110", "112",
};

static int pen_of(int m, int b, int p)
{
    switch (m) {
    case 0: return p == 0 ? ((b >> 7) & 1) | ((b >> 2) & 2) | ((b >> 3) & 4) | ((b << 2) & 8)
                          : ((b >> 6) & 1) | ((b >> 1) & 2) | ((b >> 2) & 4) | ((b << 3) & 8);
    case 1: return ((b >> (7 - p)) & 1) | (((b >> (3 - p)) & 1) << 1);
    default: return (b >> (7 - p)) & 1;
    }
}

/* nb bytes en nout puntos: w[byte][palabra] */
static void group_fill(int m, int b, int nb, int nout, uint32_t w[5][5])
{
    int ppb = m == 0 ? 2 : m == 1 ? 4 : 8, npx = nb * ppb;
    memset(w, 0, 25 * sizeof(uint32_t));
    for (int j = 0; j < nout; j++) {
        int lo, hi;
        if (m < 2) lo = hi = ((2 * j + 1) * npx) / (2 * nout);
        else { lo = (j * npx) / nout; hi = ((j + 1) * npx - 1) / nout; }
        for (int px = lo; px <= hi; px++) {
            int k = px / ppb, pen = pen_of(m, b, px % ppb);
            uint32_t v = m < 2 ? (uint32_t)pen : pen ? 1u : 2u;
            w[k][j >> 3] |= v << (4 * (j & 7));
        }
    }
}

COLD static void tables_init(void)
{
    static const uint8_t l5[3] = { 0, 16, 31 }, l6[3] = { 0, 32, 63 };
    for (int i = 0; i < 32; i++)
        hw565[i] = (uint16_t)(l5[hwrgb[i][0] - '0'] << 11 | l6[hwrgb[i][1] - '0'] << 5 | l5[hwrgb[i][2] - '0']);
    uint32_t w[5][5];
    for (int m = 0; m < 3; m++)
        for (int b = 0; b < 256; b++) {
            group_fill(m, b, 5, 32, w);
            tb0[m][b] = w[0][0];
            tb1[m][b][0] = w[1][0]; tb1[m][b][1] = w[1][1];
            tb2[m][b][0] = w[2][1]; tb2[m][b][1] = w[2][2];
            tb3[m][b][0] = w[3][2]; tb3[m][b][1] = w[3][3];
            tb4[m][b] = w[4][3];
            group_fill(m, b, 3, 16, w);
            ot0[m][b] = w[0][0];
            ot1[m][b][0] = w[1][0]; ot1[m][b][1] = w[1][1];
            ot2[m][b] = w[2][1];
        }
}

/* Las paletas de ZX-V: el color de cada hueco y los que ya usa la imagen */
#define NONE 0x10000u
static uint16_t tab_col[4][16], tab_used[4];
static int tab_dirty = 0xF, last_tab;
static uint8_t row_tab[ROWS];        /* la paleta de cada fila de la página que se dibuja */
static uint8_t line_hw[400];         /* el color del borde en cada línea del monitor */
static int mline;                    /* la línea del monitor (desde la VSYNC) */
static uint8_t line_mode;            /* el modo, tomado en la HSYNC */

/* Las ventanas: la normal y la de overscan */
static int ov, ov_need, ov_hold, ov_run, ov_quiet, fr_ov, lt_ov = -1;
static int dbl_off = 4, lt_off, d_lo = 1000, d_hi = -1;   /* ventana normal: la primera fila a la vista */
#define WIN_TOP(o)   ((o) ? 32 : 72)
#define WIN_ROWS(o)  ((o) ? 272 : 200)
#define WIN_CHARS(o) ((o) ? 48 : 40)

/* La línea que se está dibujando: su fila, cómo empezó y los cambios de
   color que ha habido (en qué carácter) */
#define MAXEV 24
static struct {
    int row;
    uint8_t col[17], mode;
    int nev;
    uint8_t ev_hc[MAXEV], ev_pen[MAXEV], ev_col[MAXEV];
} ln = { -1 };

static uint16_t mix565(uint16_t a, uint16_t b)
{
    return (uint16_t)((((a & 0xF7DE) >> 1) + ((b & 0xF7DE) >> 1)));
}

static int dist565(uint16_t a, uint16_t b)
{
    int dr = (a >> 11) - (b >> 11), dg = ((a >> 5) & 63) / 2 - ((b >> 5) & 63) / 2, db = (a & 31) - (b & 31);
    return dr * dr + dg * dg + db * db;
}

/* Una paleta con los colores need[] en sus huecos: la última que se usó si
   vale, si no la que menos cambie. Si ninguna vale, la última (sin pisar
   lo que ya usa la imagen) */
static int tab_alloc(const uint32_t *need)
{
    int best = -1, bestc = 99;
    for (int k = -1; k < 4; k++) {
        int t = k < 0 ? last_tab : k, c = 0, ok = 1;
        for (int i = 0; i < 16; i++) {
            if (need[i] == NONE) continue;
            if (tab_used[t] >> i & 1) { if (tab_col[t][i] != need[i]) { ok = 0; break; } }
            else if (tab_col[t][i] != need[i]) c++;
        }
        if (ok && c < bestc) { best = t; bestc = c; if (!c) break; }
    }
    if (best < 0) best = last_tab;
    for (int i = 0; i < 16; i++) {
        if (need[i] == NONE || (tab_used[best] >> i & 1)) continue;
        if (tab_col[best][i] != need[i]) { tab_col[best][i] = (uint16_t)need[i]; tab_dirty |= 1 << best; }
        tab_used[best] |= (uint16_t)(1u << i);
    }
    last_tab = best;
    return best;
}

/* La paleta de una línea en el modo m (4 = toda borde) con los colores col
   (nb: si tiene borde): deja la paleta y el hueco del borde */
static uint8_t lp_col[17];
static int lp_mode = -1, lp_tab, lp_bslot;

static void line_palette(int m, const uint8_t *col, int nb)
{
    if (!nb && m != 4) m += 8;
    if (lp_mode == m) {
        int i = 0;
        while (i < 17 && lp_col[i] == col[i]) i++;
        if (i == 17) return;
    }
    uint32_t need[16];
    uint16_t c[17];
    for (int i = 0; i < 17; i++) c[i] = hw565[col[i]];
    for (int i = 0; i < 16; i++) need[i] = NONE;
    int bs = 15, np = 0;
    switch (m) {
    case 0: for (int i = 0; i < 16; i++) need[i] = c[i]; np = 16; break;
    case 3: for (int i = 0; i < 16; i++) need[i] = c[i & 3]; np = 4; break;
    case 1: for (int i = 0; i < 4; i++) need[i] = c[i]; need[15] = c[16]; break;
    case 2: need[2] = c[0]; need[1] = c[1]; need[3] = mix565(c[0], c[1]); need[15] = c[16]; break;
    case 8: for (int i = 0; i < 16; i++) need[i] = c[i]; break;
    case 11: for (int i = 0; i < 16; i++) need[i] = c[i & 3]; break;
    case 9: for (int i = 0; i < 4; i++) need[i] = c[i]; break;
    case 10: need[2] = c[0]; need[1] = c[1]; need[3] = mix565(c[0], c[1]); break;
    default: need[15] = c[16]; break;
    }
    if (np) {                                    /* el borde, en una pluma de su color o la más parecida */
        int bd = 1 << 30;
        for (int i = 0; i < np; i++) { int d = dist565(c[i], c[16]); if (d < bd) { bd = d; bs = i; } }
    }
    if (m == 4) {                                /* toda borde: donde ya esté ese color */
        for (int t = 0; t < 4; t++)
            for (int i = 0; i < 16; i++)
                if ((tab_used[t] >> i & 1) && tab_col[t][i] == c[16]) { lp_tab = t; lp_bslot = i; goto done; }
    }
    lp_tab = tab_alloc(need);
    lp_bslot = bs;
done:
    for (int i = 0; i < 17; i++) lp_col[i] = col[i];
    lp_mode = m;
}

/* El color del valor v (o del borde, v = 16) en el modo m */
static uint16_t value_col(int m, int v, const uint8_t *col)
{
    if (v == 16) return hw565[col[16]];
    switch (m) {
    case 0: return hw565[col[v]];
    case 3: return hw565[col[v & 3]];
    case 1: return hw565[col[v & 3]];
    default: return v == 1 ? hw565[col[1]] : v == 2 ? hw565[col[0]] : mix565(hw565[col[0]], hw565[col[1]]);
    }
}

/* El hueco para el color c (mejor en pref): el que ya lo tiene, uno libre
   o el más parecido */
static int slot_for(uint32_t *need, uint16_t c, int pref)
{
    if (pref >= 0 && (need[pref] == c || need[pref] == NONE)) { need[pref] = c; return pref; }
    for (int i = 0; i < 16; i++) if (need[i] == c) return i;
    for (int i = 15; i >= 0; i--) if (need[i] == NONE) { need[i] = c; return i; }
    int b = 0, bd = 1 << 30;
    for (int i = 0; i < 16; i++) { int d = dist565((uint16_t)need[i], c); if (d < bd) { bd = d; b = i; } }
    return b;
}

static int vis_page;
static volatile uint32_t *back;                  /* la página donde se dibuja */
static volatile uint32_t *page_ptr(int p) { return (volatile uint32_t *)(uintptr_t)VRAM(p); }

static void fill_row(volatile uint32_t *d, int slot)
{
    uint32_t w = (uint32_t)slot * 0x11111111u;
    for (int i = 0; i < 64; i++) d[i] = w;
}

static void set_nib(volatile uint8_t *b8, int x, int v)
{
    uint8_t o = b8[x >> 1];
    b8[x >> 1] = (uint8_t)((x & 1) ? (o & 0x0F) | v << 4 : (o & 0xF0) | v);
}

#define MAXSEG 8

/* Dibuja la línea que acaba en su fila de la página */
/* Los puntos x0..x1-1 de una fila (de a dos en un byte): llenar y traducir */
static void fill_nibs(volatile uint8_t *b, int x0, int x1, int v)
{
    if (x0 & 1) { set_nib(b, x0, v); x0++; }
    uint8_t vv = (uint8_t)(v | v << 4);
    for (; x0 + 1 < x1; x0 += 2) b[x0 >> 1] = vv;
    if (x0 < x1) set_nib(b, x0, v);
}

static void xlat_nibs(volatile uint8_t *b, int x0, int x1, const uint8_t *t)
{
    if (x0 & 1) { set_nib(b, x0, t[b[x0 >> 1] >> 4]); x0++; }
    for (; x0 + 1 < x1; x0 += 2) {
        uint8_t o = b[x0 >> 1];
        b[x0 >> 1] = (uint8_t)(t[o & 15] | t[o >> 4] << 4);
    }
    if (x0 < x1) set_nib(b, x0, t[b[x0 >> 1] & 15]);
}

static void render_row(void)
{
    int row = ln.row;
    volatile uint32_t *d = back + row * 64;
    volatile uint8_t *b8 = (volatile uint8_t *)d;
    int m = ln.mode & 3, r0 = crtc[0] + 1, r1 = crtc[1];
    int wc = WIN_CHARS(ov), hs = (int)crtc[2] - 46 - (ov ? 4 : 0);
    int disp = vdisp && r1 && (crtc[8] & 0x30) != 0x30;

    /* Los trozos: dónde empieza cada uno (en puntos) y sus colores */
    int nseg = 1, sx[MAXSEG + 1];
    uint8_t scol[MAXSEG][17];
    for (int i = 0; i < 17; i++) scol[0][i] = ln.col[i];
    sx[0] = 0;
    for (int e = 0; e < ln.nev; e++) {
        int x = ((int)ln.ev_hc[e] - hs) * 512 / wc;
        if (x >= 512) break;
        if (x <= 0) { scol[0][ln.ev_pen[e]] = ln.ev_col[e]; continue; }
        if (x != sx[nseg - 1]) {
            if (nseg >= MAXSEG) break;
            for (int i = 0; i < 17; i++) scol[nseg][i] = scol[nseg - 1][i];
            sx[nseg++] = x;
        }
        scol[nseg - 1][ln.ev_pen[e]] = ln.ev_col[e];
    }
    sx[nseg] = 512;

    uint64_t bord = 0;                           /* los caracteres de borde */
    if (!disp) {
        if (nseg == 1) {
            line_palette(4, scol[0], 1);
            fill_row(d, lp_bslot);
            row_tab[row] = (uint8_t)lp_tab;
            return;
        }
        bord = ~0ull;
        m = 1;
    } else {
        uint8_t src[96];
        for (int w = 0; w < wc; w++) {
            int hc = hs + w;
            if (hc < 0 || hc >= r1 || hc >= r0) { src[2 * w] = src[2 * w + 1] = 0; bord |= 1ull << w; continue; }
            uint32_t ma = (ma_row + (uint32_t)hc) & 0x3FFF;
            uint32_t a = ((ma & 0x3FF) << 1) | ((uint32_t)(ra & 7) << 11);
            const uint8_t *p = ram_base[(ma >> 12) & 3] + a;
            src[2 * w] = p[0]; src[2 * w + 1] = p[1];
        }
        int tm = m == 3 ? 0 : m;
        const uint8_t *s = src;
        volatile uint32_t *o = d;
        if (!ov) {
            for (int k = 0; k < 16; k++, s += 5, o += 4) {
                const uint32_t *e1 = tb1[tm][s[1]], *e2 = tb2[tm][s[2]], *e3 = tb3[tm][s[3]];
                o[0] = tb0[tm][s[0]] | e1[0];
                o[1] = e1[1] | e2[0];
                o[2] = e2[1] | e3[0];
                o[3] = e3[1] | tb4[tm][s[4]];
            }
        } else {
            for (int k = 0; k < 32; k++, s += 3, o += 2) {
                const uint32_t *e1 = ot1[tm][s[1]];
                o[0] = ot0[tm][s[0]] | e1[0];
                o[1] = e1[1] | ot2[tm][s[2]];
            }
        }
    }

    if (nseg == 1) {
        line_palette(m, scol[0], bord != 0);
        row_tab[row] = (uint8_t)lp_tab;
        if (bord)                                /* el borde, carácter a carácter */
            for (int w = 0; w < wc; w++)
                if (bord >> w & 1) fill_nibs(b8, w * 512 / wc, (w + 1) * 512 / wc, lp_bslot);
        return;
    }

    /* Con trozos: los huecos de los colores de todos, y los puntos de cada
       trozo cambiados a los suyos */
    uint32_t need[16];
    uint8_t tr[MAXSEG][17];
    for (int i = 0; i < 16; i++) need[i] = NONE;
    int nv = m == 0 || m == 3 ? 16 : 4;
    for (int k = 0; k < nseg; k++) {
        for (int v = (m == 2); v < nv; v++) tr[k][v] = (uint8_t)slot_for(need, value_col(m, v, scol[k]), v);
        if (bord) tr[k][16] = (uint8_t)slot_for(need, value_col(m, 16, scol[k]), m == 1 || m == 2 ? 15 : -1);
    }
    row_tab[row] = (uint8_t)tab_alloc(need);
    lp_mode = -1;
    for (int k = 0; k < nseg; k++) {
        int same = 1;
        for (int v = (m == 2); v < nv && same; v++) if (tr[k][v] != v) same = 0;
        /* carácter a carácter: el borde se llena, lo demás se traduce */
        for (int w = sx[k] * wc / 512; w < wc; w++) {
            int x0 = w * 512 / wc, x1 = (w + 1) * 512 / wc;
            if (x0 >= sx[k + 1]) break;
            if (x0 < sx[k]) x0 = sx[k];
            if (x1 > sx[k + 1]) x1 = sx[k + 1];
            if (x0 >= x1) continue;
            if (bord >> w & 1) fill_nibs(b8, x0, x1, tr[k][16]);
            else if (!same) xlat_nibs(b8, x0, x1, tr[k]);
        }
    }
}

/* La fila de la ventana que sale en la línea y (48-431) de ZX-V. La normal,
   al doble exacto (cada línea del CPC, dos de ZX-V, como el Spectrum): de
   sus 200 filas caben 192, desde dbl_off: lo que se dibuja de verdad,
   centrado (si es de 200, sin 4 arriba y 4 abajo). La de overscan (272
   filas), estirada. */
static int win_row(int y, int o)
{
    return o ? (y - 48) * WIN_ROWS(o) / 384 : ((y - 48) >> 1) + dbl_off;
}

/* ¿La fila r de la ventana (ya dibujada en back) es de un solo color? */
static int row_plain(int r)
{
    const uint32_t *p = (const uint32_t *)(back + r * 64);
    uint32_t w = p[0];
    if ((w & 15) * 0x11111111u != w) return 0;
    for (int i = 1; i < 64; i++) if (p[i] != w) return 0;
    return 1;
}

/* Las 192 filas a la vista de lo dibujado (d_lo-d_hi): si cabe, centrado;
   si no, se esconden las filas de un solo color que se pueda (se queda la
   de antes si es igual de buena; si no, la del centro) */
static void dbl_choose(void)
{
    int h = d_hi - d_lo + 1;
    if (h <= 192) { int o = d_lo - (192 - h) / 2; dbl_off = o < 0 ? 0 : o > 8 ? 8 : o; return; }
    int lo = d_lo, hi = d_hi - 191, best = -1, bc = 1000;
    uint8_t pl[200];
    for (int r = d_lo; r < d_lo + 8 && r <= d_hi; r++) pl[r] = (uint8_t)row_plain(r);
    for (int r = d_hi - 7; r <= d_hi; r++) if (r >= d_lo + 8) pl[r] = (uint8_t)row_plain(r);
    int mid = (lo + hi) / 2;
    for (int k = 0; k <= hi - lo + 2; k++) {
        int j = k - 1, o = k == 0 ? dbl_off : mid + ((j & 1) ? (j + 1) / 2 : -(j / 2));
        if (k > 0 && o == dbl_off) continue;
        if (o < lo || o > hi) continue;
        int c = 0;
        for (int r = d_lo; r < o; r++) c += !pl[r];
        for (int r = o + 192; r <= d_hi; r++) c += !pl[r];
        if (c < bc) { bc = c; best = o; }
    }
    if (best >= 0) dbl_off = best;
}

/* La línea del monitor que sale en la línea y (0-479) del cuadro de ZX-V */
static int win_mline(int y, int o)
{
    int v;
    if (y < 48) v = WIN_TOP(o) * 384 + (y - 48) * WIN_ROWS(o), v = v < 0 ? 0 : v / 384;
    else if (y >= 432) v = WIN_TOP(o) + WIN_ROWS(o) + (y - 432) * WIN_ROWS(o) / 384;
    else v = WIN_TOP(o) + win_row(y, o);
    return v < 400 ? v : 399;
}

static void linetab_rows(int o)
{
    for (int y = 0; y < 480; y++) {
        volatile uint8_t *e = (volatile uint8_t *)(uintptr_t)(ZXV_LINE_TABLE + 8u * (uint32_t)y);
        int src = y >= 48 && y < 432 ? win_row(y, o) : 0;
        e[4] = (uint8_t)src; e[5] = (uint8_t)(src >> 8);
    }
    lt_ov = o; lt_off = dbl_off;
}

static void linetab_init(void)
{
    for (int y = 0; y < 480; y++) {
        volatile uint8_t *e = (volatile uint8_t *)(uintptr_t)(ZXV_LINE_TABLE + 8u * (uint32_t)y);
        e[0] = 0; e[1] = 0; e[2] = 0xFF; e[3] = 0xFF; e[6] = 0; e[7] = 0;
    }
    linetab_rows(0);
}

static void palettes_write(void)
{
    for (int t = 0; t < 4; t++) {
        if (!(tab_dirty >> t & 1)) continue;
        for (int i = 0; i < 16; i++) REG16(ZXV_PALETTE(t) + 2u * (uint32_t)i) = tab_col[t][i];
    }
    tab_dirty = 0;
}

/* El hueco de la paleta 0 para el color c del borde de fuera */
static int border_slot(uint16_t c)
{
    for (int i = 15; i >= 0; i--) if ((tab_used[0] >> i & 1) && tab_col[0][i] == c) return i;
    for (int i = 15; i >= 0; i--) if (!(tab_used[0] >> i & 1) && tab_col[0][i] == c) { tab_used[0] |= (uint16_t)(1u << i); return i; }
    for (int i = 15; i >= 0; i--)
        if (!(tab_used[0] >> i & 1)) { tab_col[0][i] = c; tab_used[0] |= (uint16_t)(1u << i); tab_dirty |= 1; return i; }
    int b = 0, bd = 1 << 30;
    for (int i = 0; i < 16; i++) { int d = dist565(tab_col[0][i], c); if (d < bd) { bd = d; b = i; } }
    return b;
}

/* La imagen hecha, a la vista: paletas, tabla por línea y la otra página */
static void frame_show(void)
{
    int last = -1, slot = 0;
    if (lt_ov != fr_ov || (!fr_ov && lt_off != dbl_off)) linetab_rows(fr_ov);
    for (int y = 0; y < 480; y++) {
        volatile uint8_t *e = (volatile uint8_t *)(uintptr_t)(ZXV_LINE_TABLE + 8u * (uint32_t)y);
        int hw = line_hw[win_mline(y, fr_ov)];
        if (hw != last) { slot = border_slot(hw565[hw]); last = hw; }
        e[0] = (uint8_t)slot;
        e[1] = y >= 48 && y < 432 ? row_tab[win_row(y, fr_ov)] : 0;
    }
    palettes_write();
    REG8(ZXV_V_REMAP) = 0;
    REG8(ZXV_V_FLAGS) = (uint8_t)(REG8(ZXV_V_FLAGS) | ZXV_VFLAG_LINETAB);
    vis_page ^= 1;
    REG8(ZXV_V_PAGE) = (uint8_t)vis_page;
    back = page_ptr(vis_page ^ 1);
    for (int t = 0; t < 4; t++) tab_used[t] = 0;
    lp_mode = -1;
}

COLD static void screen_init(void)
{
    zxv_set_mode(1);
    zxv_set_page(0);
    vis_page = 0;
    back = page_ptr(1);
    for (int t = 0; t < 4; t++)
        for (int v = 0; v < 16; v++) REG8(ZXV_REMAP_TABLES + 16u * (uint32_t)t + (uint32_t)v) = (uint8_t)v;
    REG16(ZXV_V_SCROLL_X) = 0; REG16(ZXV_V_SCROLL_Y) = 0;
    linetab_init();
    tab_dirty = 0xF;
}

/* ------------------------------------------------------------------ */
/* Entrada y salida                                                     */
/*                                                                      */
/* Los puertos del CPC se eligen por un bit de la dirección a 0 cada    */
/* uno (puede haber varios a la vez): A15 el Gate Array (con A14 a 1) y */
/* la RAM, A14 el CRTC, A13 la ROM de arriba, A11 el PPI, A10 y A7 el   */
/* FDC. Las esperas: un ciclo de E/S que empieza en el T t espera hasta */
/* (3 - t) mod 4 T, así que OUT (C),r dura 4 us y OUT (n),A, 3.         */

static uint8_t ppi_a, ppi_c, ppi_ctrl;

static void psg_bus(void)
{
    switch (ppi_c >> 6) {
    case 3: if (ppi_a < 16) psg_sel = ppi_a; break;
    case 2: psg_write(psg_sel, ppi_a); break;
    default: break;
    }
}

static void ppi_portc(uint8_t v)
{
    ppi_c = v;
    psg_bus();
    int m = (v >> 4) & 1;
    if (m != motor) tape_motor(m);
}

static uint8_t io_read(void *c, uint16_t p)
{
    (void)c;
    z.cyc += (3 - z.cyc) & 3;
    uint8_t v = 0xFF;
    if (!(p & 0x4000) && (p & 0x0300) == 0x0300)            /* CRTC: leer el registro */
        v = crtc_sel >= 12 && crtc_sel < 18 ? crtc[crtc_sel] : 0;
    if (!(p & 0x0800)) {                                     /* PPI */
        switch ((p >> 8) & 3) {
        case 0:
            if (ppi_ctrl & 0x10) {
                if ((ppi_c >> 6) == 1) v &= psg_sel == 14 ? kb_rows[ppi_c & 15] : psg_sel < 16 ? psg[psg_sel] : 0xFF;
                else v &= 0xFF;
            } else v &= ppi_a;
            break;
        case 1: v &= (uint8_t)(0x7E | (vs_cnt ? 1 : 0) | (tape_f >= 0 && tape_in() ? 0x80 : 0)); break;
        case 2: v &= ppi_c; break;
        default: break;
        }
    }
    if (!(p & 0x0480) && (p & 0x0100))                       /* FDC */
        v &= (p & 1) ? fdc_read() : fdc_status();
    return v;
}

static void io_write(void *c, uint16_t p, uint8_t v)
{
    (void)c;
    z.cyc += (3 - z.cyc) & 3;
    if (!(p & 0x8000)) {
        if ((v >> 6) == 3) { if (is6128) { ram_cfg = v & 7; map_update(); } }
        else if (p & 0x4000) {                               /* Gate Array */
            switch (v >> 6) {
            case 0: ga_pen = (v & 0x10) ? 16 : v & 15; break;
            case 1:
                if (ga_col[ga_pen] != (v & 31)) {
                    if (ln.row >= 0 && ln.nev < MAXEV) {
                        int hc = (z.cyc - line_t) >> 2;
                        ln.ev_hc[ln.nev] = (uint8_t)(hc > 255 ? 255 : hc < 0 ? 0 : hc);
                        ln.ev_pen[ln.nev] = ga_pen; ln.ev_col[ln.nev++] = v & 31;
                    }
                    ga_col[ga_pen] = v & 31;
                }
                break;
            case 2:
                ga_rmr = v; ga_mode = v & 3;
                if (v & 0x10) { r52 = 0; irq = 0; }
                map_update();
                break;
            }
        }
    }
    if (!(p & 0x4000)) {                                     /* CRTC */
        int f = (p >> 8) & 3;
        if (f == 0) crtc_sel = v & 31;
        else if (f == 1 && crtc_sel < 16) {
            if (crtc_sel == 1 && lat < 0) {      /* R1 a media línea */
                int hc = (z.cyc - line_t) >> 2;
                if (lat_hc >= 0 && lat_hc <= hc) lat = lat_hc;
                else lat_hc = v >= hc && v <= crtc[0] ? v : -1;
            }
            crtc[crtc_sel] = v & crtc_mask[crtc_sel];
#ifdef TRACE
            {   /* -DTRACE: las escrituras del CRTC de la imagen, en blk_off (sin cinta) */
                extern uint32_t tr_n;
                if (tr_n < 1020) blk_off[tr_n++] = (uint32_t)mline << 20 | (uint32_t)((z.cyc - line_t) >> 2) << 12 | (uint32_t)crtc_sel << 8 | v;
            }
#endif
        }
    }
    if (!(p & 0x2000)) { rom_sel = v; map_update(); }      /* la ROM de arriba */
    if (!(p & 0x0800)) {                                     /* PPI */
        switch ((p >> 8) & 3) {
        case 0: ppi_a = v; psg_bus(); break;
        case 2: ppi_portc(v); break;
        case 3:
            if (v & 0x80) { ppi_ctrl = v; ppi_a = 0; ppi_portc(0); }
            else {
                uint8_t bit = (uint8_t)(1u << ((v >> 1) & 7));
                ppi_portc((v & 1) ? (uint8_t)(ppi_c | bit) : (uint8_t)(ppi_c & ~bit));
            }
            break;
        default: break;
        }
    }
    if (!(p & 0x0480)) {                                     /* FDC */
        if (p & 0x0100) { if (p & 1) fdc_write(v); }
        /* 0xFA7E: el motor (siempre listo) */
    }
}

static uint8_t mem_read(void *c, uint16_t a) { (void)c; return rd(a); }
static void mem_write(void *c, uint16_t a, uint8_t v) { (void)c; wr(a, v); }

/* ------------------------------------------------------------------ */
/* Una imagen del CPC                                                   */
/*                                                                      */
/* Dos sucesos por línea del CRTC (de (R0 + 1) * 4 T): al empezar        */
/* (line_start: los contadores, el borde y la línea dibujada) y al      */
/* acabar la HSYNC (el contador de la interrupción y el modo). La imagen */
/* acaba en la VSYNC (si ha pasado al menos 64.000 T, como un monitor), */
/* o a los 100.000 T sin ella.                                          */

#define MIN_FRAME 64000
#define MAX_FRAME 100000

static int next_line, hs_t, hs_pending, frame_done, cyc_frame;

static void hsync_event(void)
{
    if (++r52 >= 52) { r52 = 0; irq = 1; }
    if (vs_wait && --vs_wait == 0) { if (r52 >= 32) irq = 1; r52 = 0; }
    line_mode = ga_mode;
}

static void line_start(void)
{
    if (ln.row >= 0) render_row();               /* la línea que acaba */
    int vs = crtc_line();
    if (vs && line_t >= MIN_FRAME) frame_done = 1;
    if (line_t >= MAX_FRAME) frame_done = 1;
    if (frame_done) {
        /* La VSYNC llegó antes del final de la ventana: lo que queda, borde */
        if (!no_draw) {
            int r = mline - WIN_TOP(ov);
            if (r < 0) r = 0;
            if (r < WIN_ROWS(ov)) line_palette(4, ga_col, 1);
            for (; r < WIN_ROWS(ov); r++) {
                fill_row(back + r * 64, lp_bslot);
                row_tab[r] = (uint8_t)lp_tab;
            }
        }
        for (int y = mline; y < 400; y++) line_hw[y] = ga_col[16];
        mline = 0;
    }
    if (mline < 400) line_hw[mline] = ga_col[16];
    if (vdisp && crtc[1]) {                      /* ¿algo fuera de la ventana normal? */
        int h = (int)crtc[2] - 46, w = crtc[1] < crtc[0] + 1 ? crtc[1] : crtc[0] + 1;
        if (mline < 72 || mline >= 272 || h > 0 || w > h + 40) ov_need = 1;
    }
    int row = mline - WIN_TOP(ov);
    ln.row = row >= 0 && row < WIN_ROWS(ov) && !no_draw ? row : -1;
    if (ln.row >= 0 && vdisp && crtc[1] && (crtc[8] & 0x30) != 0x30) {
        if (row < d_lo) d_lo = row;
        if (row > d_hi) d_hi = row;
    }
    if (ln.row >= 0) {
        for (int i = 0; i < 17; i++) ln.col[i] = ga_col[i];
        ln.mode = line_mode; ln.nev = 0;
    }
    if (mline < 1000) mline++;
    int len = (crtc[0] + 1) * 4;
    next_line = line_t + len;
    int hsw = crtc[3] & 15;
    int he = crtc[2] + (hsw ? hsw : 1);
    if (crtc[2] > crtc[0]) hs_pending = 0;
    else { hs_t = line_t + (he > crtc[0] + 1 ? crtc[0] + 1 : he) * 4; hs_pending = 1; }
}

static int trap_on;                  /* hay cinta y se sabe dónde está CAS READ */
static int fast_load = 1;            /* carga rápida (F6 en el selector) */

/* El bucle de espera DEC BC / LD A,B / OR C / JR NZ (el de la ROM al
   encender el motor, y muchos más): 28 T cada vuelta. Se dan de golpe las
   vueltas que caben antes del suceso siguiente, dejando la última (la que
   sale) para el Z80; queda todo como si las hubiera dado él. */
static int idle_loop(int lim)
{
    uint16_t pc = z.PC;
    if (rd((uint16_t)(pc + 1)) != 0x78 || rd((uint16_t)(pc + 2)) != 0xB1 ||
        rd((uint16_t)(pc + 3)) != 0x20 || rd((uint16_t)(pc + 4)) != 0xFB) return 0;
    if (z.cyc & 3) return 0;
    uint32_t bc = (uint32_t)(z.B << 8 | z.C), k = (uint32_t)(lim - z.cyc) / 28u;
    if (bc < 3) return 0;
    if (k > bc - 2) k = bc - 2;
    if (!k) return 0;
    bc -= k;
    z.B = (uint8_t)(bc >> 8); z.C = (uint8_t)bc;
    uint8_t a = (uint8_t)(z.B | z.C), par = a;
    par ^= par >> 4; par ^= par >> 2; par ^= par >> 1;
    z.A = a;
    z.F = (uint8_t)((a & (F_S | F_X | F_Y)) | ((par & 1) ? 0 : F_PV));
    z.cyc += (int)(28 * k);
    z.R = (uint8_t)((z.R & 0x80) | ((z.R + 4 * k) & 0x7F));
    z.MEMPTR = pc; z.Q = 0;
    return 1;
}

/* El bucle de la ROM que espera un flanco de la cinta (0x29DF en el 464,
   y sus copias): LD A,C / ADD A,2 / LD C,A / JR C,fuera / IN A,(C) / XOR L /
   AND 0x80 / JR NZ,bucle, 64 T cada vuelta. Mientras la cinta no cambia de
   nivel, se dan de golpe las vueltas que caben (C cuenta el tiempo). */
static const uint8_t edge_pat[13] = { 0x79, 0xC6, 0x02, 0x4F, 0x38, 0, 0xED, 0x78, 0xAD, 0xE6, 0x80, 0x20, 0xF3 };

static int edge_loop(int lim)
{
    uint16_t pc = z.PC;
    for (int i = 1; i < 13; i++) if (i != 5 && rd((uint16_t)(pc + i)) != edge_pat[i]) return 0;
    if ((z.cyc & 3) || z.B != 0xF5) return 0;
    tape_advance(tape_now());
    if (!tape_play || !(((gl << 7) ^ z.L) & 0x80)) return 0;
    int32_t room = (int32_t)(seg_end - tape_now()) - 64;
    if (room < 64) return 0;
    uint32_t k = (uint32_t)room / 64u, kc = (255u - z.C) / 2u, kl = (uint32_t)(lim - z.cyc) / 64u;
    if (k > kc) k = kc;
    if (k > kl) k = kl;
    if (!k) return 0;
    z.C = (uint8_t)(z.C + 2 * k);
    z.A = 0x80; z.F = F_S | F_H;
    z.cyc += (int)(64 * k);
    z.R = (uint8_t)((z.R & 0x80) | ((z.R + 9 * k) & 0x7F));
    z.MEMPTR = (uint16_t)((z.B << 8 | z.C) + 1); z.Q = 0;
    return 1;
}

/* El bucle de flancos al estilo del Spectrum (LD-EDGE), el que copian
   muchos cargadores propios del CPC (Kitsune's Curse, por ejemplo):
   INC B / RET Z / ... / LD A,0xF5 / IN A,(n) / XOR C / AND 0x80 / JR Z,bucle.
   Se da una vuelta con el Z80 para medir lo que dura y, mientras la cinta
   no cambia de nivel, se dan de golpe las que caben: solo cambian B, R y
   el tiempo (A, F y MEMPTR quedan igual en cada vuelta). Puede pasar del
   final de la línea (lim): con las interrupciones cerradas y un bucle que
   solo mira la cinta, run_frame pone luego al día las líneas que faltan. */
static uint16_t lde_pc = 0xFFFF;
static int lde_j;
static int lde_match(uint16_t pc, int j)
{
    return rd((uint16_t)(pc + j)) == 0xA9 && rd((uint16_t)(pc + j + 1)) == 0xE6 &&
           rd((uint16_t)(pc + j + 2)) == 0x80 && rd((uint16_t)(pc + j + 3)) == 0x28 &&
           (uint16_t)(pc + j + 5 + (int8_t)rd((uint16_t)(pc + j + 4))) == pc &&
           rd((uint16_t)(pc + j - 4)) == 0x3E && rd((uint16_t)(pc + j - 3)) == 0xF5 &&
           rd((uint16_t)(pc + j - 2)) == 0xDB;
}

static int lde_loop(void)
{
    uint16_t pc = z.PC;
    if (rd((uint16_t)(pc + 1)) != 0xC8 || z.IFF1) return 0;
    if (pc != lde_pc || !lde_match(pc, lde_j)) {
        int j;
        for (j = 6; j < 32 && !lde_match(pc, j); j++) {}
        if (j == 32) return 0;
        lde_pc = pc; lde_j = j;
    }
    tape_advance(tape_now());
    if (!tape_play || (((gl << 7) ^ z.C) & 0x80)) return 0;
    int c0 = z.cyc, n = 0;
    uint8_t b0 = z.B;
    do { z80f_step(&z); n++; } while (z.PC != pc && n < 24);
    if (z.PC != pc || z.B != (uint8_t)(b0 + 1)) return 1;
    int dt = z.cyc - c0;
    tape_advance(tape_now());
    if (!tape_play || (((gl << 7) ^ z.C) & 0x80)) return 1;
    int32_t room = (int32_t)(seg_end - tape_now()) - dt;
    if (room < dt) return 1;
    uint32_t k = (uint32_t)room / (uint32_t)dt, kb = 0xFEu - z.B;
    if (k > kb) k = kb;
    z.B = (uint8_t)(z.B + k);
#ifdef MEASURE
    { extern uint32_t thit, tskip; thit++; tskip += k; }
#endif
    z.cyc += dt * (int)k;
    z.R = (uint8_t)((z.R & 0x80) | ((z.R + (uint32_t)n * k) & 0x7F));
    return 1;
}

/* El retardo DEC A / JR NZ,-3 (los cargadores lo llaman en cada flanco):
   una vuelta con el Z80 para medirla y las demás de golpe, menos la última
   (también puede pasar del final de la línea, con las interrupciones
   cerradas) */
static int deca_loop(void)
{
    uint16_t pc = z.PC;
    if (rd((uint16_t)(pc + 1)) != 0x20 || rd((uint16_t)(pc + 2)) != 0xFD || z.A < 4 || z.IFF1) return 0;
    int c0 = z.cyc;
    uint8_t a0 = z.A;
    z80f_step(&z); z80f_step(&z);
    if (z.PC != pc || z.A != (uint8_t)(a0 - 1)) return 1;
    int dt = z.cyc - c0;
    uint32_t k = (uint32_t)z.A - 2u;
    z.A = (uint8_t)(z.A - k);
    z.cyc += dt * (int)k;
    z.R = (uint8_t)((z.R & 0x80) | ((z.R + 2u * k) & 0x7F));
    return 1;
}

static void run_cpu(int lim)
{
    while (z.cyc < lim) {
        if (irq && z.IFF1 && !z.ei_delay) {
            z80f_int(&z);
            irq = 0; r52 &= 0x1F;
            continue;
        }
        if (z.halted) {
            int n = (lim - z.cyc + 3) >> 2;
            z.cyc += 4 * n;
            z.R = (uint8_t)((z.R & 0x80) | ((z.R + n) & 0x7F));
            return;
        }
        if (trap_on && z.PC == cas_read_addr && rmap[0] == rom_os && cas_trap()) continue;
        if (rd(z.PC) == 0x0B && idle_loop(lim)) continue;
#ifndef NO_EDGE
        if (tape_play && rd(z.PC) == 0x79 && edge_loop(lim)) continue;
#endif
        if (tape_play && fast_load) {
            uint8_t op = rd(z.PC);
            if (op == 0x04 && lde_loop()) continue;
            if (op == 0x3D && deca_loop()) continue;
        }
        z80f_step(&z);
    }
}

/* Dónde está CAS READ en la ROM: el bloque de saltos (0xBCA1) es RST 1 y su
   dirección (con los dos bits altos para las ROM) */
static void find_cas_read(void)
{
    trap_on = 0;
#ifdef NO_TRAP                               /* para probar: la cinta, siempre por pulsos */
    return;
#endif
    if (tape_f < 0 || !fast_load) return;
    if (!cas_read_addr) {
        if (rd(0xBCA1) != 0xCF) return;
        cas_read_addr = (uint16_t)((rd(0xBCA2) | rd(0xBCA3) << 8) & 0x3FFF);
    }
    trap_on = cas_read_addr != 0;
}

static void run_frame(void)
{
    kb_update();
    if (!turbo) snd_frame_start();
    find_cas_read();
    frame_done = 0;
    while (!frame_done) {
        int lim = hs_pending && hs_t < next_line ? hs_t : next_line;
        run_cpu(lim);
        if (hs_pending && z.cyc >= hs_t && hs_t <= next_line) { hs_pending = 0; hsync_event(); }
        if (z.cyc >= next_line) { line_t = next_line; line_start(); }
    }
    cyc_frame = line_t;
#ifdef TRACE
    { extern uint32_t tr_n; static uint32_t keep; if (!keep) { for (uint32_t i = tr_n; i < 1020; i++) blk_off[i] = 0; } tr_n = 0; keep = 0; }
#endif
    fr_ov = ov;                                  /* la ventana de esta imagen, y la de la siguiente */
    if (!ov && d_hi >= d_lo) dbl_choose();
    d_lo = 1000; d_hi = -1;
    /* A la de overscan, si hace falta tres imágenes seguidas (y no en el
       arranque, con el CRTC aún sin programar): un salto suelto de la VSYNC
       no la abre */
    if (ov_quiet) { ov_quiet--; ov_need = 0; }
    ov_run = ov_need ? ov_run + 1 : 0;
    if (ov_need && (ov || ov_run >= 3)) { ov_hold = 50; ov = 1; }
    else if (ov_hold && !--ov_hold) ov = 0;
    ov_need = 0;
    z.cyc -= cyc_frame; next_line -= cyc_frame; hs_t -= cyc_frame; line_t = 0;
    tape_base += (uint32_t)cyc_frame;
    if (tape_play) tape_advance(tape_base);
    if (!turbo) snd_frame_end(cyc_frame);
    frames++;
}

COLD static void machine_reset(void)
{
    Z80Bus bus = { mem_read, mem_write, io_read, io_write, 0, 0, 0, 0, 0, 0 };
    for (int b = 0; b < (is6128 ? 8 : 4); b++) memset(bank(b), 0, 16384);
    ga_rmr = 0; ga_mode = 0; ram_cfg = 0; rom_sel = 0; ga_pen = 0;
    ov = ov_hold = ov_run = 0; ov_quiet = 50;
    memset(ga_col, 20, sizeof ga_col);
    map_update();
    memset(crtc, 0, sizeof crtc); crtc_sel = 0;
    crtc[0] = 63; crtc[1] = 40; crtc[2] = 46; crtc[3] = 0x8E; crtc[4] = 38; crtc[6] = 25; crtc[7] = 30; crtc[9] = 7;
    crtc[12] = 0x30;
    crtc_frame(); vs_cnt = 0;
    r52 = 0; irq = 0; vs_wait = 0;
    ppi_ctrl = 0x9B; ppi_a = 0; ppi_c = 0; motor = 0;
    memset(psg, 0, sizeof psg); psg_sel = 0;
    fdc_reset();
    z80f_init(&z, bus);
    z80f_reset(&z);
    z.cyc = 0; line_t = 0; next_line = 0; hs_pending = 0; mline = 0; ln.row = -1;
    snd_silence();
    cas_read_addr = 0;
    if (tape_f >= 0) tape_rewind();
}

/* ------------------------------------------------------------------ */
/* Los modelos y sus ROM                                                */

static int ieq(char a, char b)
{
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    return a == b;
}
static int has_ext(const char *n, const char *e)
{
    int ln = 0, le = 0;
    while (n[ln]) ln++;
    while (e[le]) le++;
    if (ln < le) return 0;
    for (int i = 0; i < le; i++) if (!ieq(n[ln - le + i], e[i])) return 0;
    return 1;
}

static int file_size(const char *name)
{
    zxv_dirent e;
    if (zxv_file_stat(name, &e) < 0 || (e.attr & ZXV_ATTR_DIR)) return -1;
    return (int)e.size;
}

static int load_part(const char *name, uint32_t off, uint8_t *dst)
{
    int f = zxv_file_open(name, ZXV_O_READ);
    if (f < 0) return 0;
    zxv_file_seek(f, (int32_t)off, ZXV_SEEK_SET);
    int ok = zxv_file_read(f, dst, 16384) == 16384;
    zxv_file_close(f);
    return ok;
}

/* Las ROM se leen siempre de la carpeta del programa (la de al arrancar),
   aunque el selector esté en otra */
static char rom_dir[80];
static const char *rp(const char *name)
{
    static char b[112];
    int n = 0;
    for (const char *s = rom_dir; *s && n < 80; s++) b[n++] = *s;
    if (n && b[n - 1] != '/') b[n++] = '/';
    for (const char *s = name; *s && n < 111; s++) b[n++] = *s;
    b[n] = 0;
    return b;
}

/* Las ROM de un modelo: las dos de 16 KB, o la de 32 KB con las dos */
static const char *const rom_names[2][3] = {
    { "os464.rom", "basic1-0.rom", "cpc464.rom" },
    { "os6128.rom", "basic1-1.rom", "cpc6128.rom" },
};

static int rom_kind(int m)
{
    if (file_size(rp(rom_names[m][0])) >= 16384 && file_size(rp(rom_names[m][1])) >= 16384) return 1;
    if (file_size(rp(rom_names[m][2])) >= 32768) return 2;
    return 0;
}

static const char *dos_name(void) { return file_size(rp("amsdos.rom")) >= 16384 ? "amsdos.rom" : "cpcados.rom"; }

static int load_roms(int m)
{
    int k = rom_kind(m), ok;
    if (k == 1) ok = load_part(rp(rom_names[m][0]), 0, rom_os) && load_part(rp(rom_names[m][1]), 0, rom_basic);
    else if (k == 2) ok = load_part(rp(rom_names[m][2]), 0, rom_os) && load_part(rp(rom_names[m][2]), 16384, rom_basic);
    else ok = 0;
    have_dos = m && file_size(rp(dos_name())) >= 16384 && load_part(rp(dos_name()), 0, rom_dos);
    return ok;
}

/* El modelo: 1 el 6128, 0 el 464 */
static int set_model(int m)
{
    if (m ? !have6128 : !have464) return 0;
    if (!load_roms(m)) return 0;
    is6128 = m;
    machine_reset();
    return 1;
}

/* ------------------------------------------------------------------ */
/* Snapshots .sna                                                       */

static int rf = -1, rpos, rlen;
static uint8_t rbuf[256];

static int rbyte(void)
{
    if (rpos >= rlen) {
        rlen = zxv_file_read(rf, rbuf, sizeof rbuf);
        rpos = 0;
        if (rlen <= 0) { rlen = 0; return -1; }
    }
    return rbuf[rpos++];
}
static int rbytes(uint8_t *d, int n)
{
    for (int i = 0; i < n; i++) { int c = rbyte(); if (c < 0) return i; d[i] = (uint8_t)c; }
    return n;
}

COLD static const char *load_sna(const char *name)
{
    uint8_t h[256];
    rf = zxv_file_open(name, ZXV_O_READ);
    if (rf < 0) return "No se puede abrir";
    rpos = rlen = 0;
    const char *err = 0;
    if (rbytes(h, 256) != 256 || h[0] != 'M' || h[1] != 'V' || h[5] != 'S') { err = "No es un SNA"; goto out; }
    int kb = h[0x6B] | h[0x6C] << 8;
    int want = kb > 64 || (h[0x10] >= 2 && h[0x6D] >= 2);
    if (want && !have6128) { if (kb > 64) { err = "SNA de 128K: faltan las ROM del 6128"; goto out; } want = 0; }
    if (!want && !have464) want = 1;
    if (!set_model(want)) { err = "No se pueden leer las ROM"; goto out; }
    if (kb) {
        for (int b = 0; b < (kb + 15) / 16 && b < (is6128 ? 8 : 4); b++)
            if (rbytes(bank(b), 16384) != 16384) { err = "SNA: incompleto"; goto out; }
    } else {                                     /* versión 3 comprimida: los bloques MEM0-MEM8 */
        uint8_t ch[8];
        while (rbytes(ch, 8) == 8) {
            uint32_t len = (uint32_t)(ch[4] | ch[5] << 8 | ch[6] << 16 | (uint32_t)ch[7] << 24);
            if (ch[0] == 'M' && ch[1] == 'E' && ch[2] == 'M' && ch[3] >= '0' && ch[3] <= '8') {
                int n = ch[3] - '0';
                uint32_t o = 0, i = 0;
                while (i < len && o < 65536) {
                    int c = rbyte(); i++;
                    if (c < 0) break;
                    int cnt = 1, v = c;
                    if (c == 0xE5) {
                        int k = rbyte(); i++;
                        if (k < 0) break;
                        if (k) { v = rbyte(); i++; cnt = k; } else v = 0xE5;
                    }
                    while (cnt-- && o < 65536) {
                        int b = n * 4 + (int)(o >> 14);
                        if (b < (is6128 ? 8 : 4)) bank(b)[o & 0x3FFF] = (uint8_t)v;
                        o++;
                    }
                }
                while (i < len) { rbyte(); i++; }
            } else for (uint32_t i = 0; i < len; i++) rbyte();
        }
    }
    z.F = h[0x11]; z.A = h[0x12]; z.C = h[0x13]; z.B = h[0x14]; z.E = h[0x15]; z.D = h[0x16];
    z.L = h[0x17]; z.H = h[0x18]; z.R = h[0x19]; z.I = h[0x1A];
    z.IFF1 = h[0x1B] & 1; z.IFF2 = h[0x1C] & 1;
    z.IX = (uint16_t)(h[0x1D] | h[0x1E] << 8); z.IY = (uint16_t)(h[0x1F] | h[0x20] << 8);
    z.SP = (uint16_t)(h[0x21] | h[0x22] << 8); z.PC = (uint16_t)(h[0x23] | h[0x24] << 8);
    z.IM = h[0x25] & 3;
    z.F_ = h[0x26]; z.A_ = h[0x27]; z.C_ = h[0x28]; z.B_ = h[0x29]; z.E_ = h[0x2A]; z.D_ = h[0x2B];
    z.L_ = h[0x2C]; z.H_ = h[0x2D];
    ga_pen = h[0x2E] & 0x10 ? 16 : h[0x2E] & 15;
    for (int i = 0; i < 17; i++) ga_col[i] = h[0x2F + i] & 31;
    ga_rmr = h[0x40]; ga_mode = ga_rmr & 3; line_mode = ga_mode;
    ram_cfg = h[0x41] & 7;
    crtc_sel = h[0x42] & 31;
    for (int i = 0; i < 18; i++) crtc[i] = h[0x43 + i] & crtc_mask[i];
    rom_sel = h[0x55];
    map_update();
    ppi_ctrl = h[0x59]; ppi_a = h[0x56]; ppi_c = h[0x58]; motor = (ppi_c >> 4) & 1;
    psg_sel = h[0x5A] & 15;
    for (int i = 0; i < 16; i++) psg[i] = h[0x5B + i] & psg_mask[i];
    crtc_frame();
    if (h[0x10] >= 3) {                          /* lo que sigue del CRTC y del Gate Array */
        vc = h[0xAB] & 127; ra = h[0xAC] & 31;
        adj = (h[0xB0] & 0x80) != 0; adj_n = h[0xAD] & 31;
        vs_cnt = h[0xB0] & 1 ? h[0xAF] & 15 : 0;
        vs_wait = h[0xB2] < 3 ? h[0xB2] : 0;
        r52 = h[0xB3] % 52;
        irq = h[0xB4] & 1;
        fdc.pcn = h[0x9D] < 84 ? h[0x9D] : 0;
    }
out:
    zxv_file_close(rf);
    rf = -1;
    return err;
}

/* F9: un snapshot de lo que hay (versión 3, sin comprimir): cpc00.sna, cpc01.sna... */
COLD static const char *save_sna(char *name)
{
    uint8_t h[256];
    int n;
    for (n = 0; n < 100; n++) {
        name[0] = 'c'; name[1] = 'p'; name[2] = 'c'; name[3] = (char)('0' + n / 10); name[4] = (char)('0' + n % 10);
        name[5] = '.'; name[6] = 's'; name[7] = 'n'; name[8] = 'a'; name[9] = 0;
        if (file_size(name) < 0) break;
    }
    if (n >= 100) return "Ya hay 100 snapshots";
    int f = zxv_file_open(name, ZXV_O_WRITE | ZXV_O_CREATE | ZXV_O_TRUNC);
    if (f < 0) return "No se puede escribir";
    memset(h, 0, sizeof h);
    memcpy(h, "MV - SNA", 8);
    h[0x10] = 3;
    h[0x11] = z.F; h[0x12] = z.A; h[0x13] = z.C; h[0x14] = z.B; h[0x15] = z.E; h[0x16] = z.D;
    h[0x17] = z.L; h[0x18] = z.H; h[0x19] = z.R; h[0x1A] = z.I;
    h[0x1B] = (uint8_t)z.IFF1; h[0x1C] = (uint8_t)z.IFF2;
    h[0x1D] = (uint8_t)z.IX; h[0x1E] = (uint8_t)(z.IX >> 8); h[0x1F] = (uint8_t)z.IY; h[0x20] = (uint8_t)(z.IY >> 8);
    h[0x21] = (uint8_t)z.SP; h[0x22] = (uint8_t)(z.SP >> 8); h[0x23] = (uint8_t)z.PC; h[0x24] = (uint8_t)(z.PC >> 8);
    h[0x25] = (uint8_t)z.IM;
    h[0x26] = z.F_; h[0x27] = z.A_; h[0x28] = z.C_; h[0x29] = z.B_; h[0x2A] = z.E_; h[0x2B] = z.D_;
    h[0x2C] = z.L_; h[0x2D] = z.H_;
    h[0x2E] = ga_pen == 16 ? 0x10 : ga_pen;
    for (int i = 0; i < 17; i++) h[0x2F + i] = ga_col[i];
    h[0x40] = (uint8_t)(ga_rmr & 0x0F);
    h[0x41] = ram_cfg;
    h[0x42] = crtc_sel;
    for (int i = 0; i < 18; i++) h[0x43 + i] = crtc[i];
    h[0x55] = rom_sel;
    h[0x56] = ppi_a; h[0x57] = (uint8_t)(0x7E | (vs_cnt ? 1 : 0)); h[0x58] = ppi_c; h[0x59] = ppi_ctrl;
    h[0x5A] = psg_sel;
    for (int i = 0; i < 16; i++) h[0x5B + i] = psg[i];
    h[0x6B] = is6128 ? 128 : 64;
    h[0x6D] = is6128 ? 2 : 0;
    h[0x9C] = 1;                                 /* el motor del disco */
    h[0x9D] = (uint8_t)fdc.pcn;
    h[0xA4] = 0;                                 /* CRTC de tipo 0 */
    h[0xAB] = (uint8_t)vc; h[0xAC] = (uint8_t)ra; h[0xAD] = (uint8_t)adj_n;
    h[0xAF] = (uint8_t)vs_cnt;
    h[0xB0] = (uint8_t)((vs_cnt ? 1 : 0) | (adj ? 0x80 : 0));
    h[0xB2] = (uint8_t)vs_wait; h[0xB3] = (uint8_t)r52; h[0xB4] = (uint8_t)irq;
    int ok = zxv_file_write(f, h, sizeof h) == (int)sizeof h;
    for (int b = 0; b < (is6128 ? 8 : 4); b++) ok &= zxv_file_write(f, bank(b), 16384) == 16384;
    zxv_file_close(f);
    return ok ? 0 : "No se puede escribir";
}

/* ------------------------------------------------------------------ */
/* Texto (para el selector): la letra de la ROM del CPC (0x3800), 64    */
/* columnas y 25 filas en las 200 líneas de la página que se ve.        */

static uint32_t expand[256];
enum { C_BLUE, C_YELLOW, C_WHITE, C_BLACK, C_RED, C_CYAN, C_GREY };

static void text_at(int col, int row, const char *s, int ink, int paper)
{
    uint32_t i4 = (uint32_t)ink * 0x11111111u, p4 = (uint32_t)paper * 0x11111111u;
    volatile uint32_t *pg = page_ptr(vis_page);
    for (; *s && col < 64; s++, col++) {
        uint8_t ch = (uint8_t)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g8 = rom_os + 0x3800 + ch * 8;
        for (int r = 0; r < 8; r++) {
            uint32_t e = expand[g8[r]];
            pg[(row * 8 + r) * 64 + col] = (e & i4) | (~e & p4);
        }
    }
}

static void text_line(int row, const char *s, int ink, int paper)
{
    char b[65];
    int i = 0;
    while (s[i] && i < 64) { b[i] = s[i]; i++; }
    while (i < 64) b[i++] = ' ';
    b[64] = 0;
    text_at(0, row, b, ink, paper);
}

/* Para el selector: la paleta 0 con sus colores, en toda la pantalla */
static void screen_plain(void)
{
    static const uint8_t cols[7] = { 4, 10, 11, 20, 12, 19, 0 };
    for (int i = 0; i < 7; i++) tab_col[0][i] = hw565[cols[i]];
    tab_dirty |= 1;
    palettes_write();
    for (int y = 0; y < 480; y++) {
        volatile uint8_t *e = (volatile uint8_t *)(uintptr_t)(ZXV_LINE_TABLE + 8u * (uint32_t)y);
        int src = y >= 48 && y < 432 ? (y - 48) * 200 / 384 : 0;   /* sus 200 filas, estiradas */
        e[0] = C_BLUE; e[1] = 0; e[4] = (uint8_t)src; e[5] = (uint8_t)(src >> 8);
    }
    lt_ov = -1;
    REG8(ZXV_V_FLAGS) = (uint8_t)(REG8(ZXV_V_FLAGS) | ZXV_VFLAG_LINETAB);
}

/* ------------------------------------------------------------------ */
/* Abrir un fichero                                                     */

static char auto_buf[40];

static void str_cat(char *d, const char *s) { while (*d) d++; while ((*d++ = *s++)) {} }

/* keep: meter la cinta o el disco sin reiniciar */
COLD static const char *open_file(const char *name, int keep)
{
    if (has_ext(name, ".cdt") || has_ext(name, ".tzx")) {
        const char *e = tape_insert(name);
        if (e) return e;
        if (keep) return 0;
        machine_reset();
        autotype_start(is6128 ? "|TAPE\nRUN\"\n~ " : "RUN\"\n~ ", is6128 ? 110 : 80);
        return 0;
    }
    if (has_ext(name, ".dsk")) {
        if (!is6128) {
            if (!have6128) return "Los discos van en el 6128: faltan sus ROM";
            if (!set_model(1)) return "No se pueden leer las ROM del 6128";
        }
        if (!have_dos) return "Falta amsdos.rom";
        const char *e = dsk_insert(name);
        if (e) return e;
        if (keep) return 0;
        machine_reset();
        auto_buf[0] = 0;
        if (dsk_boot_file()) { str_cat(auto_buf, "RUN\""); str_cat(auto_buf, boot_name); str_cat(auto_buf, "\n"); }
        else str_cat(auto_buf, "|CPM\n");
        autotype_start(auto_buf, 110);
        return 0;
    }
    if (has_ext(name, ".sna")) {
        const char *e = load_sna(name);
        if (e) machine_reset();
        return e;
    }
    return "No sé abrir eso";
}

/* ------------------------------------------------------------------ */
/* Selector de ficheros                                                 */

#define names ((char (*)[64])(uintptr_t)VRAM(vis_page ^ 1))   /* en la página que no se ve */
#define isdir ((uint8_t *)(uintptr_t)(VRAM(vis_page ^ 1) + MAXF * 64))      /* detrás de los nombres */
static const char *save_msg;      /* lo que pasó con el último F9 */
static int nfiles;

COLD static void scan_dir(void)
{
    zxv_dirent e;
    char cwd[64];
    int d = zxv_dir_open("");
    nfiles = 0;
    if (zxv_dir_current(cwd, sizeof cwd) >= 0 && !(cwd[0] == '/' && cwd[1] == 0)) {
        names[0][0] = '.'; names[0][1] = '.'; names[0][2] = 0; isdir[0] = 1; nfiles = 1;
    }
    if (d < 0) return;
    while (nfiles < MAXF && zxv_dir_read(d, &e) == 1) {
        int dir = (e.attr & ZXV_ATTR_DIR) != 0, l = 0;
        if (!dir && !has_ext(e.name, ".cdt") && !has_ext(e.name, ".tzx") && !has_ext(e.name, ".dsk") && !has_ext(e.name, ".sna")) continue;
        while (l < (int)sizeof e.name - 1 && e.name[l]) l++;
        memcpy(names[nfiles], e.name, (uint32_t)l);
        names[nfiles][l] = 0;
        isdir[nfiles] = (uint8_t)dir;
        nfiles++;
    }
    zxv_dir_close(d);
}

#define LIST_TOP 3
#define LIST_ROWS 17

COLD static int browser(int can_return)
{
    static int sel, top;
    const char *msg = save_msg;
    save_msg = 0;
    char cwd[64];
    scan_dir();
    screen_plain();
    if (sel >= nfiles) sel = 0;
    for (;;) {
        if (sel < top) top = sel;
        if (sel >= top + LIST_ROWS) top = sel - LIST_ROWS + 1;
        if (zxv_dir_current(cwd, sizeof cwd) < 0) cwd[0] = 0;
        char hd[65];
        hd[0] = 0;
        str_cat(hd, is6128 ? " ZXV-AmstradCPC 6128" : " ZXV-AmstradCPC 464");
        if (tape_f >= 0) str_cat(hd, "   [cinta]");
        if (dsk_f >= 0) str_cat(hd, "   [disco]");
        text_line(0, hd, C_WHITE, C_RED);
        text_line(1, cwd, C_CYAN, C_BLUE);
        text_line(2, "", C_YELLOW, C_BLUE);
        for (int i = 0; i < LIST_ROWS; i++) {
            int k = top + i;
            char b[66];
            int n = 0;
            if (k < nfiles) {
                int room = isdir[k] ? 61 : 62, l = 0;
                while (names[k][l]) l++;
                b[n++] = ' ';
                if (l <= room) for (const char *s = names[k]; *s; s++) b[n++] = *s;
                else {
                    for (int j = 0; j < room - 3; j++) b[n++] = names[k][j];
                    b[n++] = '.'; b[n++] = '.'; b[n++] = '.';
                }
                if (isdir[k]) b[n++] = '/';
            }
            b[n] = 0;
            if (k == sel) text_line(LIST_TOP + i, b, C_BLUE, C_YELLOW);
            else text_line(LIST_TOP + i, b, isdir[k] ? C_CYAN : C_YELLOW, C_BLUE);
        }
        text_line(20, msg ? msg : "", C_RED, msg ? C_WHITE : C_BLUE);
        text_line(21, " Intro: abrir y arrancar   F3: meter sin reiniciar   Esc: volver", C_BLACK, C_GREY);
        text_line(22, have464 && have6128 ? " F2: 464/6128   F4: sacar cinta y disco   F5: reiniciar"
                                          : " F4: sacar cinta y disco   F5: reiniciar", C_BLACK, C_GREY);
        text_line(23, fast_load ? " F6: carga rapida de cinta (si)   F10: volver al BASIC de ZX-V"
                                : " F6: carga rapida de cinta (no)   F10: volver al BASIC de ZX-V", C_BLACK, C_GREY);
        text_line(24, "", C_BLACK, C_BLUE);
        msg = 0;

        int k;
        while ((k = zxv_key_get()) < 0) zxv_wait_vblank();
        if (k == 0xF000 + 0x52 && sel > 0) sel--;
        else if (k == 0xF000 + 0x51 && sel + 1 < nfiles) sel++;
        else if (k == 0xF000 + 0x4B) sel = sel > LIST_ROWS ? sel - LIST_ROWS : 0;
        else if (k == 0xF000 + 0x4E && nfiles) sel = sel + LIST_ROWS < nfiles ? sel + LIST_ROWS : nfiles - 1;
        else if (k == 27 && can_return) return 0;
        else if (k == 0xF000 + 0x3B && have464 && have6128) {                   /* F2 */
            if (!set_model(!is6128)) msg = " No se pueden leer las ROM";
            else if (!is6128) dsk_eject();
        }
        else if (k == 0xF000 + 0x3D) { tape_eject(); dsk_eject(); }             /* F4 */
        else if (k == 0xF000 + 0x3F) fast_load = !fast_load;                     /* F6 */
        else if (k == 0xF000 + 0x3E) { machine_reset(); return 1; }             /* F5 */
        else if (k == 0xF000 + 0x43) { snd_silence(); zxv_exit_to_basic(0); }                      /* F10 */
        else if (k == 8) { if (zxv_dir_change("..") == 0) { scan_dir(); sel = top = 0; } }
        else if ((k == 13 || k == 0xF000 + 0x3C) && nfiles) {                    /* Intro, F3 */
            if (isdir[sel]) {
                if (zxv_dir_change(names[sel]) == 0) { scan_dir(); sel = top = 0; }
                else msg = " No se puede entrar";
            } else {
                msg = open_file(names[sel], k != 13);
                if (!msg) return 1;
            }
        } else if (k > ' ' && k < 127 && nfiles) {
            for (int i = 1; i <= nfiles; i++) {
                int j = (sel + i) % nfiles;
                if (ieq(names[j][0], (char)k)) { sel = j; break; }
            }
        }
    }
}

/* ------------------------------------------------------------------ */

static uint8_t hits_prev[32];
static int key_hit(int hid)
{
    uint8_t now = REG8(ZXV_I_KEY_HITS + (uint32_t)(hid >> 3)), bit = (uint8_t)(1u << (hid & 7));
    int hit = (now ^ hits_prev[hid >> 3]) & bit;
    hits_prev[hid >> 3] = (uint8_t)((hits_prev[hid >> 3] & ~bit) | (now & bit));
    return hit != 0;
}
static void hits_sync(void) { for (int i = 0; i < 32; i++) hits_prev[i] = REG8(ZXV_I_KEY_HITS + (uint32_t)i); }

#ifdef MEASURE
uint32_t tcount, tcost, thit, tskip;
#endif

int main(void)
{
    if (zxv_dir_current(rom_dir, sizeof rom_dir) < 0) rom_dir[0] = 0;
    have464 = rom_kind(0) != 0;
    have6128 = rom_kind(1) != 0;
    if (!have464 && !have6128) {
        zxv_report_error(1, "Faltan las ROM: os464.rom y basic1-0.rom");
        return 1;
    }
    for (int v = 0; v < 256; v++) {
        uint32_t w = 0;
        for (int i = 0; i < 8; i++) if (v & (0x80 >> i)) w |= 0xFu << (4 * i);
        expand[v] = w;
    }
    screen_init();                               /* borra la VRAM: antes que las tablas */
    tables_init();
    REG8(ZXV_S_AY_STEREO) = ZXV_AY_STEREO_ABC;
    if (!set_model(have464 ? 0 : 1)) {
        zxv_report_error(2, "No se pueden leer las ROM del CPC");
        return 1;
    }
    hits_sync();
    while (zxv_key_get() >= 0) {}

    browser(1);                                  /* Esc: el BASIC del CPC */
    hits_sync();

    int acc = 0;
    for (;;) {
        zxv_wait_vblank();
        if (key_hit(0x3A)) {                     /* F1: selector */
            while (zxv_key_get() >= 0) {}
            snd_silence();
            browser(1);
            hits_sync();
            while (zxv_key_get() >= 0) {}
        }
        if (key_hit(0x3E)) machine_reset();      /* F5 */
#ifdef TRACE
        if (key_hit(0x43)) {                     /* F10 con -DTRACE: crtc.bin */
            int f = zxv_file_open("crtc.bin", ZXV_O_WRITE | ZXV_O_CREATE | ZXV_O_TRUNC);
            if (f >= 0) { zxv_file_write(f, blk_off, 8160); zxv_file_close(f); }
        }
#endif
        if (key_hit(0x42)) {                     /* F9: snapshot */
            static char nm[12], m[40];
            save_msg = save_sna(nm);
            if (!save_msg) { m[0] = 0; str_cat(m, " Guardado: "); str_cat(m, nm); save_msg = m; }
        }
        if (key_hit(0x43)) { snd_silence(); zxv_exit_to_basic(0); } /* F10 */
        while (zxv_key_get() >= 0) {}

        if (tape_play && fast_load) {
            /* La cinta anda: imágenes seguidas, sin sonido ni dibujar, hasta
               el siguiente VBLANK; una de cada ocho veces, la última se
               dibuja (dibujar cuesta lo que dos o tres sin dibujar) */
            static int tf;
            uint32_t t0 = zxv_time_us();
            if (!turbo) { snd_silence(); turbo = 1; tf = 0; }
            int draw = (++tf & 7) == 0;
            uint32_t t = t0, cost = 0;
            no_draw = 1;
            do {
                autotype_step();
                run_frame();
                uint32_t n = zxv_time_us();
                cost = n - t; t = n;
#ifdef MEASURE
                { extern uint32_t tcount, tcost; tcount++; tcost += cost; }
#endif
            } while (tape_play && t - t0 + (draw ? 3 : 1) * cost < 19000);
            no_draw = 0;
            if (draw && tape_play) {             /* la última, dibujada */
                autotype_step();
                run_frame();
                frame_show();
            }
#ifdef MEASURE
            {   /* -DMEASURE: imágenes del CPC por cada 250 de ZX-V con la cinta */
                extern uint32_t tcount, tcost; static uint32_t nz;
                if (++nz == 250) {
                    static char b[64]; int i = 0; extern uint32_t thit, tskip;
                    uint32_t v[4] = { tcount, tcost / (tcount ? tcount : 1), thit / (tcount ? tcount : 1), tskip / (thit ? thit : 1) };
                    for (int q = 0; q < 4; q++) {
                        uint32_t x = v[q]; char tt[12]; int j = 0;
                        do { tt[j++] = (char)('0' + x % 10); x /= 10; } while (x);
                        while (j) b[i++] = tt[--j];
                        b[i++] = q < 3 ? ' ' : '\n';
                    }
                    int f = zxv_file_open("turbo.txt", ZXV_O_WRITE | ZXV_O_CREATE | ZXV_O_TRUNC);
                    if (f >= 0) { zxv_file_write(f, b, (uint32_t)i); zxv_file_close(f); }
                    nz = 0; tcount = 0; tcost = 0; thit = tskip = 0;
                }
            }
#endif
            acc = 0;
            continue;
        }
        turbo = 0;
        acc += 50;
        if (acc < 60) continue;
        acc -= 60;
#ifdef MEASURE
        uint32_t m0 = zxv_time_us();
#endif
        autotype_step();
        run_frame();
        frame_show();
#ifdef MEASURE
        {   /* -DMEASURE: cada 250 imágenes, medida.txt con el tiempo por imagen */
            static uint32_t sum, mx, nf;
            uint32_t d = zxv_time_us() - m0;
            sum += d; if (d > mx) mx = d;
            if (++nf == 250) {
                static char b[64]; int i = 0;
                static uint32_t wa, wm;          /* lo peor hasta ahora */
                if (sum / nf > wa) wa = sum / nf;
                if (mx > wm) wm = mx;
                uint32_t v[4] = { sum / nf, mx, wa, wm };
                for (int k = 0; k < 4; k++) {
                    char t[12]; int j = 0; uint32_t x = v[k];
                    do { t[j++] = (char)('0' + x % 10); x /= 10; } while (x);
                    while (j) b[i++] = t[--j];
                    b[i++] = k == 3 ? '\n' : ' ';
                }
                int f = zxv_file_open("medida.txt", ZXV_O_WRITE | ZXV_O_CREATE | ZXV_O_TRUNC);
                if (f >= 0) { zxv_file_write(f, b, i); zxv_file_close(f); }
                sum = mx = nf = 0;
            }
        }
#endif
    }
}
