/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Codigo que corre DENTRO de GTA VI, en nuestro bloque RWX (ver state.h).
 * Imagen plana y autonoma: sin imports. Todo lo que necesita (direcciones del
 * juego, funciones del sistema, configuracion) lo escribe el payload en `st`.
 *
 * Dos piezas:
 *
 *  hook()        Va en el slot 0 de la vtable del wave player de radio, como el
 *                mixer de radio305 (ZackBeal/radio305-ps5, src/game/mixer/mixer.c).
 *                Llama primero a lo que habia en el slot (GenerateFrame u otro mod),
 *                y despues, si este wave player es la radio sintonizada del
 *                vehiculo, COPIA sus dos buffers de canal a nuestro anillo. En modo
 *                "sumar" no toca el audio del juego. La primera llamada crea el
 *                hilo de salida.
 *
 *  out_thread()  Hilo propio dentro del proceso del juego, que SI tiene cupo de
 *                audio (un payload suelto no: lo dice VI-Patch, svc/vi_radio_svc.c).
 *                Abre sceAudioOutOpen(0xFF, MAIN, 0, 256, 48000, float 8 canales),
 *                lee el anillo y saca centro y traseros con un upmix matricial y
 *                retardo Haas (el mismo de la app Surround Test).
 *
 * Reglas: nunca leer punteros del juego que no sean el propio wave player y los
 * globales que ya usa radio305 (mixer). El estado del vehiculo y la emisora lo
 * lee el payload con mdbg (que no puede tirar abajo el juego) y nos da un
 * "permiso" que vence solo: si el payload muere, a los 2 s dejamos de capturar.
 */
#include "state.h"

typedef unsigned short u16;
typedef unsigned char  u8;

extern struct rs_state st __attribute__((visibility("hidden")));
extern float ring[2 * RS_RING] __attribute__((visibility("hidden")));
extern float outb[RS_GRAIN * RS_NCH] __attribute__((visibility("hidden")));
extern float dmid[RS_DLY] __attribute__((visibility("hidden")));
extern float dside[RS_DLY] __attribute__((visibility("hidden")));

typedef rs_u64 (*fn6_t)(rs_u64, rs_u64, rs_u64, rs_u64, rs_u64, rs_u64);
typedef int (*thread_t)(rs_u64 *tid, const void *attr, void *(*entry)(void *), void *arg, const char *name);
typedef int (*usleep_t)(unsigned int us);
typedef int (*init_t)(void);
typedef int (*open_t)(int user, int type, int index, unsigned int len, unsigned int freq, unsigned int param);
typedef int (*output_t)(int handle, const void *ptr);
typedef int (*close_t)(int handle);
typedef int (*vib_t)(int handle, const u8 *motors);   /* {motor grande, motor chico} */

#define LOAD(p)      __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v)  __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define CAS(p, e, v) __atomic_compare_exchange_n((p), (e), (v), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)

/* Otro wave player puede quedarse con "la radio" si el dueno no fue llamado en
 * este numero de llamadas al slot (todas las instancias suman: 12.000-26.000 por
 * segundo segun radio305, o sea ~0,1-0,2 s). */
#define OWNER_STALE_CALLS 2500u

static void *out_thread(void *arg);
static void *vib_thread(void *arg);
int vib_hook(int handle, const u8 *motors) __attribute__((visibility("hidden")));

static void start_thread(void) {
    rs_u32 z = RS_THR_NONE;
    if (!CAS(&st.thr_flag, &z, RS_THR_CREATING)) return;
    if (!st.fn_thread || !st.fn_open || !st.fn_output) {
        STORE(&st.thr_flag, RS_THR_FAILED);
        return;
    }
    rs_u64 tid = 0;
    int rc = ((thread_t)st.fn_thread)(&tid, 0, out_thread, 0, "rs_surround");
    st.thr_rc = rc;
    STORE(&st.thr_flag, rc == 0 ? RS_THR_OK : RS_THR_FAILED);
}

/* El hilo del mando se crea recien cuando hace falta: funcion y handle conocidos. */
static void start_vib(void) {
    rs_u32 z = RS_THR_NONE;
    if (!CAS(&st.vthr_flag, &z, RS_THR_CREATING)) return;
    STORE(&st.vib_entry, (rs_u64)vib_hook);
    rs_u64 tid = 0;
    const int rc = st.fn_usleep ? ((thread_t)st.fn_thread)(&tid, 0, vib_thread, 0, "rs_vib") : -1;
    STORE(&st.vthr_flag, rc == 0 ? RS_THR_OK : RS_THR_FAILED);
}

__attribute__((section(".text.hook")))
rs_u64 hook(rs_u64 a, rs_u64 b, rs_u64 c, rs_u64 d, rs_u64 e, rs_u64 f) {
    const rs_u64 r = ((fn6_t)st.old)(a, b, c, d, e, f);
    const rs_u32 calls = ++st.calls;
    if (!LOAD(&st.enabled)) return r;
    if (LOAD(&st.thr_flag) == RS_THR_NONE) start_thread();
    if (LOAD(&st.vthr_flag) == RS_THR_NONE && LOAD(&st.vib_on) && st.fn_vib && st.fn_thread) start_vib();

    /* permiso del payload: vence solo si el payload deja de renovarlo */
    if (!LOAD(&st.active) || (rs_s32)(LOAD(&st.lease) - calls) <= 0) return r;

    const u8 *self = (const u8 *)a;
    if (*(const u16 *)(self + st.off_sound_id) != LOAD(&st.target)) return r;
    st.hits++;

    /* un solo wave player es "la radio" (ver radio305 mixer.c: si no, se suman copias) */
    rs_u64 own = LOAD(&st.owner);
    if (own != a) {
        const int busy = own && calls - LOAD(&st.owner_seen) < OWNER_STALE_CALLS;
        if (busy || !CAS(&st.owner, &own, a)) {
            st.foreign++;               /* otro emisor de la misma emisora: no lo tocamos */
            /* sus buffers tampoco sirven para medir el volumen (duck.h): anotarlos */
            for (rs_u32 k = 0; k < 2; ++k) {
                const rs_u32 id = *(const u16 *)(self + 0x8 + 2 * k);
                rs_u32 j = 0;
                while (j < RS_FSRC && ((volatile rs_u32 *)st.fsrc)[j] != id) ++j;
                if (j == RS_FSRC) ((volatile rs_u32 *)st.fsrc)[st.fsrc_n++ & (RS_FSRC - 1u)] = id;
            }
            return r;
        }
        st.switches++;
    }
    STORE(&st.owner_seen, calls);

    const rs_u64 mx = *(volatile const rs_u64 *)st.mixer;
    if (!mx) return r;
    const rs_u64 pool = *(volatile const rs_u64 *)(mx + st.pool_off);
    if (!pool) return r;
    const rs_u32 n = *(const u16 *)(self + 0x78);
    st.nch_seen = n;
    if (n == 0 || n > 8) return r;
    const rs_u32 id0 = *(const u16 *)(self + 0x8);
    const rs_u32 id1 = n > 1 ? *(const u16 *)(self + 0xA) : id0;
    if (id0 == 0xFFFF || id1 == 0xFFFF) return r;
    volatile float *b0 = (volatile float *)(pool + ((rs_u64)id0 << 10));
    volatile float *b1 = (volatile float *)(pool + ((rs_u64)id1 << 10));

    st.src0 = id0, st.src1 = id1;

    /* copia del tick al anillo (el dueno se llama una vez por tick) */
    const rs_u32 w = st.wpos;
    float pk = st.peak_in * 0.98f;      /* decae en ~1 s */
    for (rs_u32 i = 0; i < RS_GRAIN; ++i) {
        const rs_u32 k = ((w + i) & (RS_RING - 1)) * 2;
        float l = b0[i], rr = b1[i];
        /* si el buffer trae basura (NaN, infinito), silencio: no puede entrar al anillo */
        if (!(l > -8.0f && l < 8.0f)) l = 0.0f, st.bad_in++;
        if (!(rr > -8.0f && rr < 8.0f)) rr = 0.0f, st.bad_in++;
        ((volatile float *)ring)[k] = l;
        ((volatile float *)ring)[k + 1] = rr;
        const float al = l < 0 ? -l : l;
        if (al > pk) pk = al;
    }
    st.peak_in = pk;
    STORE(&st.wpos, w + RS_GRAIN);
    st.ticks++;

    /* modo reemplazar: silenciar la radio del juego, solo si nuestro puerto suena */
    if (LOAD(&st.mode) == RS_MODE_REEMPLAZAR && LOAD(&st.running) && st.open_rc > 0) {
        for (rs_u32 ch = 0; ch < n; ++ch) {
            const rs_u32 id = *(const u16 *)(self + 0x8 + 2 * ch);
            if (id == 0xFFFF) continue;
            volatile float *o = (volatile float *)(pool + ((rs_u64)id << 10));
            for (rs_u32 i = 0; i < RS_GRAIN; ++i) o[i] = 0.0f;
        }
        st.zeroed++;
    }
    return r;
}

/* ------------------------------------------------------------ hilo de salida */

static float lfe_lp(float x) {
    const float k = 0.015585f;     /* 1 - e^(-2*pi*120/48000): ~120 Hz, dos polos */
    st.lp1 += k * (x - st.lp1);
    st.lp2 += k * (st.lp1 - st.lp2);
    return st.lp2;
}

/* Lo ultimo antes del puerto. Un solo NaN en un puerto float deja muda la salida entera
 * de la consola, no solo la nuestra (paso con la v3): se cambia por silencio. */
static float clampf(float v) {
    if (v >= -1.0f && v <= 1.0f) return v;
    if (v > 1.0f && v < 1e6f) return 1.0f;
    if (v < -1.0f && v > -1e6f) return -1.0f;
    st.bad_out++;
    return 0.0f;
}

/* v si esta entre lo y hi, si no def (tambien con NaN) */
static float sane(float v, float lo, float hi, float def) { return v >= lo && v <= hi ? v : def; }

/* Arma un bloque de 256 frames x 8 canales en outb. Exportada para la prueba en la PC.
 *
 * Latencia: el anillo se mantiene en `latency` frames con una lectura a ritmo
 * variable (interpolacion lineal, como mucho 2% mas rapida o mas lenta). Sin esto
 * el llenado deriva entre el reloj del mixer del juego y el del puerto, y el
 * atraso de los traseros crecia hasta sonar como eco. El error se promedia en
 * ~0,5 s para que el diente de sierra de los ticks no module el tono. */
#define RS_STEP_MAX   0.02f
#define RS_STEP_GAIN  (0.02f / 512.0f)   /* 512 frames de exceso = 2% */
#define RS_NEED       (RS_GRAIN + RS_GRAIN / 32u + 2u)   /* lo que consume un bloque al 2% + interpolacion */

/* Margen automatico: el juego no entrega los ticks a ritmo perfecto, y con un buffer
 * justo (6 ms) eso daba 3,7 microcortes por segundo en los traseros. Cada corte corto
 * agranda el buffer un poco; tras 5 minutos sin ninguno, se achica de a menos. */
#define RS_LAT_UP     96u
#define RS_LAT_DOWN   32u
#define RS_LAT_CAP    960u
#define RS_JITTER     24u       /* bloques (128 ms): un corte mas largo es una pausa, no un atraso */
#define RS_LAT_CALM   56250u    /* 5 minutos */

/* Vibracion: cuanto pide el grave (la senal del subwoofer antes de su ganancia, asi no
 * depende del balance ni del volumen). Los golpes pesan mas que un bajo sostenido, y el
 * maximo reciente normaliza: un tema suave tambien marca el ritmo. */
static void rumble_step(float pk) {
    float e = sane(st.venv, 0.0f, 8.0f, 0.0f) * 0.93f;             /* cae en ~75 ms */
    if (pk > e) e = pk;
    float a = sane(st.vavg, 0.0f, 8.0f, 0.0f), m = sane(st.vmax, 0.0f, 8.0f, 0.0f) * 0.9985f;   /* 3,5 s */
    a += (e - a) * 0.008f;                                        /* ~0,7 s */
    if (e > m) m = e;
    st.venv = e, st.vavg = a, st.vmax = m;
    const float ref = m > 0.01f ? m : 0.01f, body = e / ref;
    float beat = (e - a) / (0.6f * ref);
    beat = beat < 0.0f ? 0.0f : beat > 1.0f ? 1.0f : beat;
    float x = 0.35f * body * body + 0.75f * beat;
    if (x > 1.0f) x = 1.0f;
    const float g = sane(st.vib_gain, 0.0f, 1.0f, 0.0f);
    rs_u32 v = 0;
    if (x > 0.12f && g > 0.0f) v = (rs_u32)((40.0f + 215.0f * x) * g);   /* menos de ~40 no se siente */
    STORE(&st.rumble, v > 255u ? 255u : v);
}

void rs_render(void) {
    volatile float *o = (volatile float *)outb;
    const rs_u32 blk = ++st.rblk;
    if (st.lat_extra && blk - st.lat_at > RS_LAT_CALM) {
        st.lat_extra = st.lat_extra > RS_LAT_DOWN ? st.lat_extra - RS_LAT_DOWN : 0u;
        st.lat_at = blk;
    }
    rs_u32 lat = st.latency + (st.lat_extra > RS_LAT_CAP ? RS_LAT_CAP : st.lat_extra);
    lat = lat < RS_NEED ? RS_NEED : lat > RS_RING / 2 ? RS_RING / 2 : lat;
    const rs_u32 w = LOAD(&st.wpos);
    rs_u32 rp = st.rpos;
    rs_u32 fill = w - rp;
    float frac = st.rfrac;

    if (fill > RS_RING) {                         /* nos pasaron por encima: saltar */
        rp = w - lat, fill = lat, frac = 0.0f, st.over++;
    }
    if (!st.playing) {
        if (fill >= lat) {
            st.playing = 1, st.primes++, st.err_avg = 0.0f;       /* integ se conserva: es la deriva */
            if (st.under && blk - st.under_at < RS_JITTER) {      /* volvio enseguida: fue un atraso */
                st.jitters++, st.lat_at = blk;
                if (st.lat_extra < RS_LAT_CAP) st.lat_extra += RS_LAT_UP;
            }
        }
    } else if (fill > lat + 4096u) {              /* muy atrasados (pausa larga, etc.): alcanzar */
        rp = w - lat, fill = lat, frac = 0.0f, st.over++;
    }
    const int have = st.playing && fill >= RS_NEED;
    if (st.playing && !have) st.playing = 0, st.under++, st.under_at = blk;

    float step = 1.0f;
    if (have) {
        st.err_avg += ((float)fill - (float)lat - st.err_avg) * 0.03f;
        /* PI: la parte integral absorbe la diferencia de relojes, asi el anillo
         * vuelve exactamente al objetivo en vez de quedar corrido. */
        float in = st.integ + st.err_avg * RS_STEP_GAIN * 0.002f;
        if (in > RS_STEP_MAX) in = RS_STEP_MAX;
        if (in < -RS_STEP_MAX) in = -RS_STEP_MAX;
        st.integ = in;
        step = 1.0f + st.err_avg * RS_STEP_GAIN + in;
        if (step > 1.0f + RS_STEP_MAX) step = 1.0f + RS_STEP_MAX;
        if (step < 1.0f - RS_STEP_MAX) step = 1.0f - RS_STEP_MAX;
    }
    st.step = step;

    rs_u32 d1 = st.delay;
    if (d1 > RS_DLY - 1) d1 = RS_DLY - 1;
    const int replace = st.mode == RS_MODE_REEMPLAZAR;
    const int todos = st.mix == RS_MIX_TODOS;
    /* Volumen: el del menu por lo que bajo el juego la radio (dialogos, locutor). Se
     * persigue por bloque (5,3 ms), baja en ~60 ms y sube en ~350 ms, y dentro del
     * bloque va en rampa: nunca salta. Con el mod callado se pone directo. */
    const float want = sane(st.master, 0.0f, 1.0f, 0.36f) * sane(st.duck, 0.0f, 1.0f, 1.0f);
    const float v0 = st.fade > 0.0f ? sane(st.vol, 0.0f, 1.0f, want) : want;
    const float v1 = v0 + (want - v0) * (want < v0 ? 0.085f : 0.015f);
    const float dv = (v1 - v0) / (float)RS_GRAIN;
    float vol = v0;
    float g[RS_NCH];
    rs_u32 map[RS_NCH];
    for (rs_u32 k = 0; k < RS_NCH; ++k) {
        g[k] = sane(st.gain[k], 0.0f, 2.0f, 0.0f);
        map[k] = st.map[k] & 7u;
    }
    float pk[RS_NCH];
    for (rs_u32 k = 0; k < RS_NCH; ++k) pk[k] = st.peak[k] * 0.98f;   /* decae en ~1 s */

    st.lp1 = sane(st.lp1, -8.0f, 8.0f, 0.0f), st.lp2 = sane(st.lp2, -8.0f, 8.0f, 0.0f);
    float L0 = sane(st.last[0], -8.0f, 8.0f, 0.0f), R0 = sane(st.last[1], -8.0f, 8.0f, 0.0f);
    float fade = sane(st.fade, 0.0f, 1.0f, 0.0f);
    rs_u32 dw = st.dly_w;
    float pklfe = 0.0f;

    for (rs_u32 i = 0; i < RS_GRAIN; ++i) {
        float L, R;
        if (have) {
            const rs_u32 k0 = (rp & (RS_RING - 1)) * 2, k1 = ((rp + 1) & (RS_RING - 1)) * 2;
            const volatile float *rg = (const volatile float *)ring;
            L = rg[k0] + (rg[k1] - rg[k0]) * frac;
            R = rg[k0 + 1] + (rg[k1 + 1] - rg[k0 + 1]) * frac;
            frac += step;
            while (frac >= 1.0f) frac -= 1.0f, rp++;
            L0 = L, R0 = R;
            fade += 1.0f / 256.0f;                /* entra en un bloque (5 ms): sin clic */
            if (fade > 1.0f) fade = 1.0f;
        } else {
            fade -= 1.0f / 256.0f;                /* se corta: el ultimo frame se apaga en 5 ms */
            if (fade < 0.0f) fade = 0.0f;
            L = L0, R = R0;
        }
        L *= fade, R *= fade;
        const float mid = (L + R) * 0.5f, side = (L - R) * 0.5f;
        ((volatile float *)dmid)[dw] = todos ? L : mid;     /* en "todos" la linea guarda L y R */
        ((volatile float *)dside)[dw] = todos ? R : side;
        const rs_u32 r1 = (dw - d1) & (RS_DLY - 1);
        dw = (dw + 1) & (RS_DLY - 1);
        const float a1 = ((volatile float *)dmid)[r1], b1 = ((volatile float *)dside)[r1];

        float ch[RS_NCH];
        ch[RS_FL] = replace ? L : 0.0f;
        ch[RS_FR] = replace ? R : 0.0f;
        ch[RS_C] = mid;
        ch[RS_LFE] = lfe_lp(mid);
        const float al = ch[RS_LFE] < 0 ? -ch[RS_LFE] : ch[RS_LFE];
        if (al > pklfe) pklfe = al;
        if (todos) {                              /* "todos los parlantes": L y R tal cual */
            ch[RS_SL] = ch[RS_BL] = a1;
            ch[RS_SR] = ch[RS_BR] = b1;
        } else {                                  /* envolvente: mid +- side, el side abre la imagen */
            ch[RS_SL] = ch[RS_BL] = 0.6f * a1 + 0.8f * b1;
            ch[RS_SR] = ch[RS_BR] = 0.6f * a1 - 0.8f * b1;
        }

        float phys[RS_NCH];
        for (rs_u32 k = 0; k < RS_NCH; ++k) phys[k] = 0.0f;
        for (rs_u32 k = 0; k < RS_NCH; ++k) phys[map[k]] += ch[k] * g[k] * vol;
        vol += dv;

        /* tono de prueba al abrir el puerto: 440 Hz por el trasero izq. y despues el der. */
        if (st.chime_left) {
            const float c = st.osc_c, s = st.osc_s;
            st.osc_c = c * 0.99834182f - s * 0.05756403f;   /* rotacion de 2*pi*440/48000 */
            st.osc_s = s * 0.99834182f + c * 0.05756403f;
            const rs_u32 left = st.chime_left--, total = st.chime_ms * 48u;
            const rs_u32 pos = total - left, half = total / 2u;
            const rs_u32 inhalf = pos < half ? pos : pos - half;
            float env = 1.0f;
            if (inhalf < 480u) env = (float)inhalf / 480.0f;                 /* 10 ms de subida */
            else if (half - inhalf < 480u) env = (float)(half - inhalf) / 480.0f;
            phys[map[pos < half ? RS_SL : RS_SR]] += st.osc_s * 0.25f * env;
        }

        for (rs_u32 k = 0; k < RS_NCH; ++k) {
            const float v = clampf(phys[k]);
            o[i * RS_NCH + k] = v;
            const float a = v < 0 ? -v : v;
            if (a > pk[k]) pk[k] = a;
        }
    }

    STORE(&st.rpos, rp);
    st.rfrac = frac;
    st.last[0] = L0, st.last[1] = R0;
    st.fade = fade;
    st.vol = v1;
    st.dly_w = dw;
    for (rs_u32 k = 0; k < RS_NCH; ++k) st.peak[k] = pk[k];
    rumble_step(pklfe);
}

static void *out_thread(void *arg) {
    (void)arg;
    STORE(&st.running, 1u);
    st.init_rc = st.fn_init ? ((init_t)st.fn_init)() : 0;   /* ALREADY_INIT da igual */
    const int h = ((open_t)st.fn_open)(0xFF, 0, 0, RS_GRAIN, 48000, st.param);
    st.open_rc = h;
    if (h <= 0) {
        STORE(&st.running, 0u);
        return 0;
    }
    st.osc_c = 1.0f, st.osc_s = 0.0f;
    st.chime_left = st.chime_ms * 48u;
    while (!LOAD(&st.quit)) {
        rs_render();
        const int rc = ((output_t)st.fn_output)(h, (const void *)st.out_buf);  /* bloquea ~5,3 ms */
        st.last_out_rc = rc;
        st.blocks++;
        if (rc < 0) {
            st.out_err++;
            if (st.fn_usleep) ((usleep_t)st.fn_usleep)(5333);
        }
    }
    if (st.fn_close) ((close_t)st.fn_close)(h);
    st.open_rc = 0;
    STORE(&st.running, 0u);
    return 0;
}

/* ----------------------------------------------------------- vibracion del mando */

/* Lo que pide la musica ahora mismo (0 si esta apagada o el audio no corre). */
static rs_u32 music_rumble(void) {
    return LOAD(&st.enabled) && LOAD(&st.vib_on) && LOAD(&st.running) ? LOAD(&st.rumble) : 0u;
}

/* Reemplaza a scePadSetVibration en el GOT del juego: su vibracion (choques, disparos)
 * sigue saliendo, y en el motor grande gana la mas fuerte de las dos. */
int vib_hook(int handle, const u8 *motors) {
    const vib_t real = (vib_t)st.fn_vib;
    st.vib_calls++;
    if (!motors || handle != LOAD(&st.pad_handle)) return real(handle, motors);
    const u8 l = motors[0], s = motors[1];
    STORE(&st.game_vib, (rs_u32)l | (rs_u32)s << 8);
    const rs_u32 m = music_rumble();
    if (m <= l) return real(handle, motors);
    volatile u8 mix[2];
    mix[0] = (u8)m, mix[1] = s;
    return real(handle, (const u8 *)mix);
}

#define VIB_US      12000u
#define VIB_KEEP    33u      /* repetir cada ~0,4 s aunque no cambie: la vibracion caduca sola */

static void *vib_thread(void *arg) {
    (void)arg;
    rs_u32 last = 0, age = 0;
    for (;;) {
        ((usleep_t)st.fn_usleep)(VIB_US);
        const rs_s32 h = LOAD(&st.pad_handle);
        rs_u32 m = music_rumble();
        if (h <= 0 || LOAD(&st.vib_err) > 100u) m = 0;            /* el mando no la acepta: no insistir */
        if (!m && !last) continue;                                /* nada que hacer: el mando es del juego */
        const rs_u32 dif = m > last ? m - last : last - m;
        if (m && dif < 6u && ++age < VIB_KEEP) continue;
        const rs_u32 gv = LOAD(&st.game_vib), l = gv & 255u;
        volatile u8 mix[2];
        mix[0] = (u8)(m > l ? m : l), mix[1] = (u8)(gv >> 8);
        const int rc = ((vib_t)st.fn_vib)(h, (const u8 *)mix);
        st.vib_rc = rc;
        if (rc < 0) st.vib_err++;
        else st.vib_err = 0, st.vib_sent++;
        last = m, age = 0;
    }
    return 0;
}
