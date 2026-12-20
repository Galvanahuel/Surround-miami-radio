# Hallazgos: radio surround en GTA VI (PS5 jailbreak)

Investigación del 19/12/2026. Fuente: código de VI-Patch, radio305-ps5 y miami-ytradio.

## Objetivo

Que la música de la radio del vehículo salga por todos los parlantes del sistema
surround, en lugar de solo los frontales.

## Cómo están hechos los mods de GTA VI en PS5

No tocan los archivos del juego. **Parchean memoria en runtime.**

- Se cargan como payload ELF con un loader (etaHEN / ps5debug-NG en puerto 744).
- Hookean funciones por offset absoluto sobre `eboot.bin`, base de módulo `0x400000`.
- Técnicas: swap de slot de vtable (una escritura de 8 bytes), hooks `E9` de 5 bytes
  sobre prólogos de función, y "code caves" en espacio libre del módulo.
- Los RPF9 del juego nunca se tocan (y de hecho no se pueden escribir: TOC cifrada).
- Todo queda atado a un build exacto. Al actualizar el juego, todos los offsets mueren.

## Mapa de la cadena de audio de la radio

Verificado de forma cruzada: los tres proyectos coinciden en estos offsets.
Juego: **PPSA38500 v01.002.001** (VI-Patch soporta además 01.002.002).

| Qué | Dirección (RVA) | Notas |
|---|---|---|
| vtable del wave player de radio | `0xA395598` | slot 0 = `GenerateFrame` |
| `GenerateFrame` original | `0x6049F0` | el hook se instala acá |
| Global del mixer | `0xDD42B98` | pool de buffers en `+0x28` |
| Stride de buffer de canal | `0x400` | 256 frames x 4 bytes (float32) |
| Audio engine | `0xE7BB860` | tick del mixer en `+0x1548` |
| **Cantidad de canales del wave player** | `this+0x78` | **u16, el loop está topeado en 8** |
| Tabla de buffers de canal | `this+0x8+i*2` | índices u16 |
| Sound id de la estación | `this+0x34` | u16 |
| Radio manager | `0xDCEC6C0` | cantidad en `+0x840` |
| Getter del emisor de radio del vehículo | `0x2C83F0` | de VI-Patch |
| Hash de la estación oculta | `0xFD094486` | la usan los tres mods |

### El loop de canales (idéntico en VI-Patch `ri.c` y radio305 `mixer.c`)

```c
u32 n = *(const u16*)(self + 0x78);
for (u32 ch = 0; ch < n && ch < 8; ++ch) {
    if (n == 1) out[i] = (blk[i] + blk[256+i]) * 0.5f;   // downmix mono
    else { const float* src = blk + (ch & 1) * 256; out[i] = src[i]; }
}
```

**Este es el hallazgo central.** El wave player admite hasta 8 buffers de canal, no 2.
Los mods actuales rellenan esos buffers alternando L, R, L, R... (`ch & 1`), sin
contenido propio para centro, LFE ni traseros. La cañería multicanal ya existe.

Lo que queda por saber: cuánto vale `n` para el wave player de la radio, y si la etapa
de posicionamiento 3D que viene después colapsa lo que escribas. La doc de radio305 dice
que "el mixer del juego hace la colocación 3D, el ducking y la pausa", así que el
espacializador está río abajo del punto donde escribimos. Ese es el riesgo real.

## Dos rutas posibles

### Ruta A — ensanchar el camino interno (barata, resultado incierto)

1. Leer y loguear `n = *(u16*)(wp + 0x78)` del wave player de la radio. **Este número
   decide todo y cuesta una tarde.** Si ya es > 2, los mods actuales están metiendo L/R
   alternado en buffers surround y el problema es mucho más chico de lo que parece.
2. Si `n == 2`, intentar elevarlo y aprovisionar los índices extra en `this+0x8+i*2`.
3. Reemplazar `src = blk + (ch & 1)*256` por un mapeo 5.1 real: ch0=L, ch1=R, ch2=centro,
   ch3=LFE, ch4=trasero L, ch5=trasero R. Para que envuelva, los traseros no deben ser
   copia: conviene un upmix matricial (mid al centro, side a los traseros) o un retardo
   Haas de 10-20 ms con EQ suave.
4. Riesgo: la colocación 3D posterior puede volver a colapsarlo. Hay que medirlo.

### Ruta B — saltear el espacializador del juego (más confiable)

VI-Patch ya tiene el precedente: su camino legacy "TV" abre **su propio puerto de audio**
desde el módulo SceShellUI, sin pasar por el juego:

```c
tv = ao_open(0xFF, 0, 0, GRAIN, 48000, 1);  // param 1 = s16 estéreo
```

El cambio es el último argumento: **`param 2` = S16 8CH**. Confirmado en la investigación
de passthrough de PS5:

```cpp
sceAudioOutOpen(kSystemUser, 0, 0, carrier.grain_frames, carrier.sample_rate, 2 /* S16 8CH */);
```

- LPCM de 6 canales (5.1) funciona mapeado sobre el puerto de 8 canales.
- 256 frames @ 48 kHz; el grain se dimensiona `grain_frames * 16` bytes (8 ch x 2 bytes).
- Puede hacer falta `sceAudioOutExConfigureOutput(0, 0, 6, 1, 0)` para pasar el HDMI a
  LPCM 6ch, **después** de abrir el puerto. Reset: `(0, 0, 0xFF, 0xFF, 0)`.
- El orden de canales del puerto de 8 no está documentado: hay que determinarlo
  empíricamente mandando un tono por un canal a la vez.

Da surround discreto real porque nunca toca el espacializador. Lo que se pierde es el
comportamiento in-game: ducking, pausa y el fade al bajar del auto. Se puede
reimplementar leyendo estado del juego, que es algo que estos mods ya hacen
(`GET_VEHICLE_PED_IS_IN` en `0x6AEEB50`, radio manager en `0xDCEC6C0`).

### Ruta C — parchear el espacializador (la más elegante, sin mapear)

Marcar el emisor de la radio como fuente 2D / no posicional. Nadie mapeó esa zona
todavía. Puntos de partida: el getter del emisor en `0x2C83F0` y el radio manager.

## Recomendación

Ruta B es la que cumple el objetivo tal como está planteado, y tiene implementación de
referencia funcionando para el puerto de 8 canales. Pero vale hacer **primero** el
experimento de la Ruta A paso 1, porque son pocas horas y puede ahorrar el proyecto entero.

## Restricciones a respetar

- Build exacto **01.002.001**. Si el juego se actualiza, todos los offsets se rompen.
  No dejar que la consola actualice.
- Firmwares confirmados por miami-ytradio: 10.01, 11.60, 13.20 (PS5 Pro), 13.40, 13.60.
- Solo modo historia. **Nunca online**: es baneo seguro.
- radio305 y miami-ytradio son GPL-3.0: un fork tiene que seguir siendo GPL-3.0.
- Colisión de memoria: VI-Patch ocupa `0xE800000`-`0xE840000` y miami-ytradio usa
  `0xE802C80`-`0xE805F00`. Cuidado al correr forks junto con VI-Patch.

## Corrección a una conclusión previa

Descarté este proyecto diciendo que GTA VI exige firmware 14.10+ y que por eso no podía
convivir con el jailbreak. **Es falso.** Lo decían varios medios, pero los mods reales
corren sobre el build de lanzamiento en firmware 13.60 y anteriores. El requisito de
14.x que reportó la prensa aplica a otra cosa (presumiblemente PSN o builds parcheados),
no a correr el juego offline.
