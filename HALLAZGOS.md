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

## MEDICION EN CONSOLA (20/12/2026) — resultado definitivo

Corrido con radio-diag sobre la consola real, manejando varios minutos y cambiando
de emisora. Build verificado: `vtable[0]` apunta a `GenerateFrame`, base `0x400000`.

| Dato | Valor medido |
|---|---|
| Observaciones de wave player de radio (estacion real) | 127 |
| Emisoras distintas capturadas | 6 (154, 14, 16, 18, 31, 33) |
| **Canales (`+0x78`) en esas 127 observaciones** | **2 en el 100%** |
| Indice de canal maximo en todo el log | 1 (o sea, 2 canales) |
| Observaciones con audio estereo vivo en ch0 y ch1 | 63 |

### La radio es estereo duro

**No hay un solo caso con mas de 2 canales.** El motor le asigna exactamente 2 slots
del pool por wave player de radio, normalmente consecutivos (ej. `ch0=741 ch1=742`).

### La medicion es confiable

63 observaciones leyeron audio real: `nozero=256/256` en ambos canales, con picos
entre 0.43 y 0.84 y **ligeramente distintos entre L y R** (0.721 vs 0.733, 0.836 vs
0.771). Esa descorrelacion es musica estereo genuina, lo que confirma que estabamos
leyendo float32 de verdad del mixer. Los picos absurdos (~2.4e38) que aparecen en el
log vienen de slots libres o reciclados, no de instancias vivas.

### Consecuencia: la ruta A queda descartada

La esperanza de que `n` ya fuera > 2 no se cumplio. Para meter 5.1 por el mixer habria
que hacer que el wave player **reserve 6 slots en vez de 2**, es decir cambiar el
comportamiento de asignacion del motor, no solo el codigo de mezcla. Es cirugia
profunda y con alto riesgo de cuelgue, para un resultado que ademas el espacializador
de abajo puede volver a colapsar.

**La ruta B (puerto de audio propio) pasa a ser el camino.**

### Hallazgos incidentales

- Los objetos **se reciclan**: una misma direccion cambia de contenido entre muestras.
  La estacion `65535` (0xffff) marca un wave player libre o inactivo.
- Los objetos con `n=1` y estacion `0xffff` son otros sonidos del juego, no la radio.
- `POOL_STRIDE 0x400` y la tabla de indices en `+0x8` quedan **confirmados**: las
  direcciones calculadas (`pool + idx*0x400`) leen audio valido.
- `radiomgr [0xe0ec6c0]` dio **0** y `tick [engine+0x1548]` dio **0**. Esos dos offsets
  no sirven tal como los anote, o apuntan a otra cosa en este build. No son necesarios
  para la ruta B, pero no hay que confiar en ellos.

### Segunda corrida del diagnostico (20/12/2026, pid=138)

Una segunda pasada de radio-diag sobre el mismo build dio `mixer = 0`, `engine = 0` y
`radiomgr = 0`, y aborto sin poder escanear. No es que los offsets esten mal: el
`vtable[0]` verifico OK en la misma corrida, asi que la lectura de memoria del juego
funcionaba. Lo que cambio fue el momento.

**El payload lee los globales una sola vez, apenas detecta el proceso.** El proceso
`eboot.bin` aparece en la tabla de procesos antes de que el motor de audio se
inicialice, asi que si el payload engancha temprano, lee ceros y se da por vencido.
En la primera corrida (pid=108) engancho mas tarde y los leyo poblados.

Consecuencia practica: cualquier cosa que lea esos globales tiene que **reintentar hasta
que den distinto de cero**, no leer una vez. `fill_game()` en radio-surround ya lo hace
(vuelve a llamar a `game_setup()` mientras `g_pool` sea 0), pero el diagnostico viejo no.

## MEDICION DE LA RUTA B EN CONSOLA (20/12/2026)

Leido en vivo desde el menu web del payload corriendo en la consola (192.168.1.98),
con el juego cerrado y tambien con el juego abierto.

| Llamada | Resultado |
|---|---|
| `sceAudioOutOpen(0xFF, 0, 0, 256, 48000, 2)` | handle `0x20000000`, **8 canales** |
| `sceAudioOutSetVolume(flag=0xFF, 0 dB)` | **0** (exito) |
| `sceAudioOutOutput` | **256** por bloque, **0 fallos en 98.000 bloques** |
| `sceAudioOutExConfigureOutput(0,0,6,1,0)` | **0x809B00FF** (falla) |
| Ritmo del bucle | **184,4 bloques/s** contra 187,5 teoricos (0,98x) |
| Sonido en los parlantes | **ninguno**, en ningun canal fisico (0 a 7) |

### El puerto esta clockeado pero no llega a la salida

Que el bucle vaya a 0,98x del ritmo teorico significa que `sceAudioOutOutput` **bloquea
esperando al reloj de audio**: si el puerto fuera un descarte inmediato, el contador
volaria a miles de bloques por segundo. Hay un consumidor real tomando los bloques a
48 kHz.

**Pero eso no prueba que el audio llegue a los parlantes.** Un puerto puede estar
clockeado por el subsistema de audio y aun asi descartarse rio abajo, o ir a un sink que
nadie mezcla hacia el HDMI. La distincion importa: toda la cadena del lado del proceso
da exito y el sonido igual no sale.

### Los dos sospechosos

1. **`sceAudioOutExConfigureOutput` falla.** Es justo la llamada que deberia pasar la
   salida HDMI a LPCM multicanal. Sin eso, un puerto de 8 canales puede no tener a donde
   ir.
2. **El puerto se abria con `userId = 0xFF`, que es el usuario SISTEMA.** VI-Patch usa
   `0xFF`, pero **desde dentro de SceShellUI**, que ya es un proceso de sistema. Desde un
   payload suelto, el mismo valor puede dar un puerto que abre, acepta datos y se clockea
   sin que nadie lo mezcle.

Por eso el payload ahora barre combinaciones de `(type, userId, param)` desde el menu, en
vez de asumir una. El caso que mas separa es el **altavoz del mando** (`type = 4`,
mono): si ahi suena, el payload puede sacar audio y el problema es especificamente el
ruteo al HDMI; si no suena en ninguna combinacion, la conclusion es que un payload suelto
no puede sacar audio y hay que inyectar en SceShellUI, como la hipotesis previa.

### Una sola apertura de puerto por vida del proceso (21/12/2026)

Leido en vivo del menu web, build de las 01:01:

```
p_type=0  p_user=255  p_param=1      <- ultima apertura EXITOSA: MAIN estereo sistema
port=-1   open_rc=0x80260011         <- ahora no abre ninguna combinacion
blocks=12762  out_rc=256  out_err=0  <- saco audio ~68 s y se corto
uid=-1                               <- sceUserServiceGetInitialUser no devolvio usuario
```

`p_type`, `p_user` y `p_param` solo se escriben cuando la apertura tiene exito, asi que
cuentan la secuencia completa: en el arranque el intento de **8 canales fallo** y cayo a
estereo, el puerto funciono ~68 s, y el primer boton del menu lo cerro. Desde entonces
**ninguna combinacion vuelve a abrir**, ni siquiera `MAIN 8ch sistema`, que es exactamente
la que habia funcionado en la corrida de las 18:55.

**Conclusion: el proceso tiene una sola apertura exitosa de puerto por vida.** Un intento
fallido no consume el cupo (en el arranque fallo 8ch y despues abrio estereo), pero
`sceAudioOutClose` es una puerta de ida. Reabrir en caliente no es una opcion: la
combinacion hay que elegirla **antes** de la unica apertura, o sea en el arranque.

`0x80260011` esta en la familia `0x8026xxxx` de `libSceAudioOut`. La wiki de psdevwiki
ubica `0x80260010`-`0x80260012` como errores de memoria, **recurso de sistema** y evento
de transferencia. No encontre una fuente que fije el nombre exacto del `0x...11`, pero el
dato decisivo no depende del nombre: **la misma combinacion que funciono al abrir falla al
reabrir**, asi que lo que agota el recurso es haber abierto y cerrado, no la combinacion.

Tambien digno de anotar: que el 8ch fallara en un arranque y funcionara en el anterior
quiere decir que **la disponibilidad de 8 canales varia entre arranques**. No es
determinista por la combinacion sola.

### El log del arranque, leido por HTTP (21/12/2026)

Con `/api/log` ya se puede leer el arranque entero sin USB ni FTP. Tres sesiones seguidas
dicen lo mismo:

```
simbolos: Init=si SetVolume=si ExConfigureOutput=si
sceAudioOutInit -> 0 (0)
sceUserServiceGetInitialUser -> -2137784316 (0x80940004)
sceAudioOutOpen(user=0xff, type=4 PADSPK, param=0, 1 ch) -> 0x80260011
sceAudioOutOpen(user=0xff, type=0 MAIN,   param=2, 8 ch) -> 0x20000000
  sceAudioOutSetVolume(flag=0xff, 0dB) -> 0
  sceAudioOutExConfigureOutput(0,0,6,1,0) -> 0x809B00FF
```

Tres cosas:

1. **`sceUserServiceGetInitialUser` falla con `0x80940004`.** Se llamaba
   `sceUserServiceInitialize(NULL)` y eso no inicializa nada: el parametro es una struct
   con la prioridad del hilo interno. Sin usuario real, `PADSPK` no se puede probar, y es
   justo la prueba que separa "el proceso no puede sacar audio" de "el ruteo al HDMI
   falla". Por eso el altavoz del mando nunca iba a sonar.

2. **`PADSPK` falla con `0x80260011` en un proceso RECIEN arrancado**, antes de cualquier
   `sceAudioOutClose`. Eso **matiza la conclusion anterior**: `0x80260011` no es solo
   "se agoto el cupo por haber cerrado un puerto". Aparece tambien en el primer intento
   cuando la combinacion no es valida para este proceso, como PADSPK con el usuario
   sistema, que no tiene mando asociado. Lo que sigue en pie es que tras un
   `sceAudioOutClose` ninguna combinacion vuelve a abrir, pero el codigo por si solo no
   prueba agotamiento.

3. **`MAIN` 8ch abre siempre** (`0x20000000`), con volumen 0 dB y `sceAudioOutOutput`
   devolviendo 256 con 0 fallos, y aun asi no se oye nada. Lo unico que falla en esa
   combinacion es `sceAudioOutExConfigureOutput`, con **`0x809B00FF`**, que es de otra
   familia de errores (`0x809B....`) y no de `libSceAudioOut`.

   *(Antes reporte ese codigo como `0x80D11BFF`: lo transcribi mal a mano. El valor real
   es `0x809B00FF`.)*

### Lo que todavia no se probo

Nunca se escucho un tono por un puerto **estereo** funcionando. En la corrida donde el
puerto quedo en estereo, `tone_ch` estaba en -1, o sea la sonda en pausa. Y como
`tone_ch` no se guardaba en la config, cada recarga para probar una combinacion volvia a
dejar la sonda muda. Es el agujero mas barato de tapar y va primero.

### Hallazgos incidentales de esta sesion

- **El socket aceptado hereda `O_NONBLOCK`** del socket de escucha en FreeBSD. Como
  `recv()` se llama microsegundos despues del `accept()`, devolvia `EAGAIN` y el menu
  cerraba la conexion sin contestar. `SO_RCVTIMEO` no aplica a sockets no bloqueantes.
  Esto hizo que durante toda la sesion anterior no hubiera forma de confiar en que un
  cambio hecho desde el celular hubiera llegado al payload.
- **Quitar el USB o suspender la consola no mata el payload.** Una instancia vieja se
  queda con el puerto de audio y con el 8080, y la nueva salia en el lock *antes* de
  abrir el log, sin dejar rastro.
- El mod **nunca copiaba el log al USB**, aunque el README lo prometia.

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

## Cambio de rumbo: app homebrew antes que el mod (22/12/2026)

La ultima prueba del payload colgo la consola (antes se habia cortado la musica del
menu; en ese arranque `sceAudioOutInit` dio `0x80260002` = BUSY y todos los open
`0x8026000F` = NOT_INIT). Se pauso el mod y se hizo **Surround Test** (`app/`), una app
con icono que reproduce musica y tonos por todos los parlantes. Todo lo que sigue sale
de leer el codigo fuente de cada proyecto (clonado), no de memoria.

### Por que el payload no sonaba (hipotesis principal)

- Los homebrew que SI suenan en PS5 (RetroArch, FFplay, Nativehbl) usan el backend de
  SDL-PS5 (`src/audio/ps5/SDL_ps5audio.c`), que abre **exactamente igual** que
  nosotros: `sceAudioOutOpen(0xFF, MAIN, 0, n, 48000, fmt)`, solo mono o estereo.
- La diferencia es como se lanzan. websrv (`src/ps5/hbldr.c`) no los carga como
  payload: crea la app falsa `FAKE00000` (eboot de PSNow), la lanza con
  `sceSystemServiceLaunchApp` y el usuario en primer plano, la frena con ptrace antes
  de `main()` y ejecuta el ELF adentro. O sea, corren como **app grande** con foco.
- Nuestro payload corria como proceso suelto de elfldr. No esta probado que esa sea la
  causa del silencio; la app es justamente el experimento que lo decide.

### Datos verificados

- Homebrew en websrv: carpeta en `/data/homebrew`, `/mnt/usbN/homebrew` o
  `/mnt/extN/homebrew` con `homebrew.js` o `eboot.elf` y `sce_sys/icon0.png`
  (`assets/localStore.js`). `homebrew.js` devuelve `{path, cwd, env, args}`.
- El tile "Homebrew Launcher" es `/user/app/FAKE00000` con `deeplinkUri`
  `http://127.0.0.1:8080`, instalado con `sceAppInstUtilAppInstallTitleDir`
  (NID `Wudg3Xe3heE`) y authid `0x4801000000000013` (`src/ps5/sys.c`).
- Codigos de error (shadPS4 `audioout_error.h`, fpPS4): `0x80260002` BUSY,
  `0x8026000E` ALREADY_INIT, `0x8026000F` NOT_INIT, `0x80260011` SYSTEM_RESOURCE.
  `0x80940004` y `0x809B00FF` no aparecen en ninguna fuente.
- Formatos: 0/1/2 = S16 mono/estereo/8CH, 3/4/5 = float, 6/7 = S16/float 8CH STD.
  8CH = L R C LFE LS RS LE RE; STD intercambia los pares 4-5 y 6-7 (shadPS4
  `audioout.cpp`, fpPS4). Sale de emuladores, no de hardware: se confirma con la
  prueba de parlantes de la app.
- `sceAudioOutGetPortState` devuelve en `channel` los canales de la salida real
  (struct de 32 bytes, shadPS4/fpPS4): la app lo muestra.
- En PS5, SDL no renombra `main` (`include/SDL_main.h` no tiene rama PS5): hay que
  ocultar el splash y salir con `sceSystemServiceLoadExec("exit", 0)` a mano.
- Ningun homebrew publico de PS5 abre 8 canales. Ese sigue siendo el punto sin probar.

## La app como app nativa instalable con ShadowMount+ (23/12/2026)

El formato websrv (`homebrew.js` + ELF) no se instala con el flujo del usuario
(copiar a `/data/homebrew` y que ShadowMount+ lo registre). Verificado en el
código y la documentación de proyectos que funcionan en consola:

- ShadowMount+ registra carpetas con `eboot.bin` y `sce_sys/param.json` en la raíz
  (README, "Correct directory layout"), en `/data/homebrew`, `/mnt/usbN/homebrew`,
  etc. Sin `sce_sys/icon0.png` no registra el título (README de PS5_Ghostship).
- Las apps homebrew que se instalan así (ProsperoStore PPSA99000, OliSe Player,
  Stella PS5, Fallout 2 CE, PICO-8) usan la plantilla
  BlackBearRevived/ps5-native-app-boilerplate: `eboot.bin` como FSELF de
  desarrollo + `sce_module/libc.prx` (runtime propio) + `sce_sys/`.
- El video de SDL no funciona dentro de una app instalada (OliSe,
  `src/display_native.cpp`): hay que dibujar por VideoOut directo. SDL sí sirve
  para el mando, los eventos y el audio (OliSe).
- Volver de `main` o llamar a `exit` cuelga la app (plantilla,
  `docs/TROUBLESHOOTING.md`): se cierra con el botón PS.
- Dentro del sandbox, ShadowMount+ monta `/data` y `/mnt/usbN`/`/mnt/extN`
  (`src/sm_fakelib.c`), pero no deja listar carpetas (EPERM, OliSe
  `src/library.cpp`). OliSe lo resuelve con `music/index.txt` y con el
  "jailbreak a pedido" de etaHEN (`/download0/etahen_jailbreak`).
- La consola solo arranca la app si sus archivos tienen permisos 777: si no,
  CE-107750-0 (README de ProsperoStore).
- La libc del sistema exporta `_Assert` y no `__assert`: un `assert()` compilado
  con los headers del SDK no enlaza en una app nativa.
- Se descartan el lanzamiento por websrv y el tile propio experimental
  (`install-icon.elf`). El CI ya no compila `payload/` ni `mod/`.

## La 0.2 se caía al abrir: printf a stdout (23/12/2026)

- Síntoma: pantalla negra, error y "la aplicación dejó de funcionar". `crash.txt` y el
  `debug.log` de ShadowMount+ (`[MDBG] game error`) coinciden: SIGSEGV, escritura en
  `0x100016402`, `RIP 0x4005e7`, último paso "arranque", `log.txt` vacío.
- Reproduciendo el enlace de la plantilla (mismo `ps5-pie.ld`, mismo orden de objetos)
  `0x5e7` cae dentro de `lg()`, en la parte que escribía a stdout (`printf`, `putchar`).
- stdout no está inicializado en una app nativa de la plantilla: su `libc.prx` es un shim
  (`docs/RUNTIME_SHIM.md`) y el código de la plantilla nunca usa `printf` (el
  self-update-helper escribe con `write(STDOUT_FILENO)`). OliSe escribe a un archivo.
- En el enlace real, las funciones de libc van a `libSceLibcInternal` (está antes que
  `libc_stub_weak` en el orden de DT_NEEDED); el conversor asigna cada símbolo al primer
  módulo de DT_NEEDED que lo exporta (`sce_module_writer.cpp`).
- Arreglo (0.3): `lg()` solo escribe al archivo. `tools/check_imports.py` corre en cada
  build y falla si algo importa `__stdoutp` o un símbolo de `libc` que el shim
  no exporta. La SDL2 de pacbrew importa `__stdinp` y `__stderrp` (caminos sin usar; OliSe
  enlaza las mismas librerías): quedan como aviso.
- ShadowMount+ instala bien desde la raíz del pendrive. La mudanza a `/data/homebrew` con
  el explorador pasó por la API de ShadowMount+ ("async game source move"): falló una vez
  con *File exists* y, al completarse, la copia en `/data/homebrew` no se volvió a registrar.

## La 0.3 funciona en consola (23/12/2026)

- Arranca, suena por todos los parlantes y reproduce música. `GetPortState`: salida
  primaria con **6 canales** (5.1) con un puerto Float 8 canales.
- Listar carpetas da `EPERM` en `/app0`, `/data`, `/download0` y `/mnt/usb0`, y etaHEN no
  respondió al pedido de jailbreak en 2 s. La 0.4 agrega el cliente de elevación de la
  plantilla (`lapy.elf` por el puerto 9021), igual que OliSe Player.
- `shadows.mp3` empieza con `....ftypisom`: es un MP4/AAC con la extensión cambiada, no un
  MP3 roto. La 0.4 detecta el formato por el contenido.
- El tono de 60 Hz no sonaba en los traseros: la app no distingue canales al generarlo;
  es el manejo de graves del receiver con parlantes "small".
- Altavoz del mando: puerto `PADSPK` = 4, S16 mono = 0 y `sceAudioOutOutputs` con
  `{s32 handle; void *ptr}` (shadPS4 `audioout.h`). Con el usuario sistema daba
  `0x80260011` en el payload; la 0.4 lo abre con el usuario en primer plano.

## Retomar el mod con lo aprendido en la app (23/12/2026)

Fuentes releídas (clonadas de nuevo): ZiZc3/VI-Patch (`src/radio/svc/`), ZackBeal/radio305-ps5
(`src/game/`, `docs/gta6-radio-re.md`) y OnlyMoisties/gta6-menu-base (`FUNCTIONS.md`).

### Por qué el payload nunca sonó: confirmado por VI-Patch

`vi_radio_svc.c` lo dice en la primera línea: el servicio de parlantes se inyecta en SceShellUI
porque ese proceso **"tiene el cupo de audio que a los payloads les falta"**. Coincide con lo que
medimos: el payload abría, se clockeaba y no sonaba; la app (proceso de aplicación) suena por 6
canales con un puerto Float 8 canales. **Conclusión: el audio surround tiene que salir de un proceso
con cupo de audio, y el juego mismo es uno** (es la app en primer plano).

### Lo que ya está probado en consola por radio305 (sin ptrace, sin VI-Patch)

- Un bloque RWX dentro del juego: un bootstrap de un solo uso en un hueco del bss se monta en el
  slot 0 de la vtable del wave player de radio, y el **propio hilo de audio del juego** llama a su
  `mmap` de libkernel (`block_mapper.cpp`, `boot/boot.s`). Nunca se frena el juego: ptrace lo rompe.
- Hook de mezcla: slot 0 de la vtable apunta a código propio que llama al original y después toca los
  buffers de canal `[[0xDD42B98]+0x28] + id*0x400` (`mixer/mixer.c`). Una llamada por tick de 256 frames.
- Estado legible del radio manager: emisora sintonizada `[mgr+0xF68]` (u16 sound id en +8), vehículo
  actual `+0xF98`, radio encendida `+0x1008`. Un "dueño" por emisora para no sumar dos copias.
- Las funciones de otras librerías del juego se resuelven desde el payload con
  `kernel_dynlib_handle` + `kernel_dynlib_resolve` (`ps5_game_kernel.cpp`).

### El juego importa sceAudioOut

`gta6-menu-base/FUNCTIONS.md`: el eboot importa `sceAudioOutOpen/Output/Close/SetVolume` (GOT en
`0xF60F880`...) además de `sceAudioOut2*`. O sea, `libSceAudioOut` está cargada en el proceso del juego.

### Plan propuesto: abrir el puerto de 8 canales desde dentro del juego

1. **Captura (hook de solo lectura):** el mismo slot 0 que usa radio305; para el wave player dueño de la
   emisora sintonizada, con vehículo y radio encendida, copia ch0/ch1 a un anillo en nuestro bloque.
   No toca los buffers del juego.
2. **Salida:** un hilo propio en el juego (el bootstrap llama a `scePthreadCreate` igual que llama a
   `mmap`) abre `sceAudioOutOpen(0xFF, MAIN, 0, 256, 48000, Float 8CH)` y saca el upmix.
3. **Modo "sumar" (por defecto):** el juego sigue sacando los frontales (con ducking, pausa y volumen);
   nuestro puerto agrega centro y traseros con un retardo de 10-20 ms (Haas), así nunca adelantan a los
   frontales. Si el puerto no abre, no se pierde nada: el juego suena como siempre.
4. **Modo "reemplazar" (opcional):** además pone en cero los buffers del juego y sacamos los 6 canales.
   Se pierde ducking y volumen del juego; sirve para comparar.
5. Fuera del vehículo, radio apagada o emisora sin dueño: fundido a silencio, el juego queda solo.

Lo que no tiene precedente y hay que medir primero: crear un hilo en el juego y abrir un segundo
puerto de audio desde su proceso. Por eso el primer hito es una sonda que solo hace eso (un tono por
los traseros unos segundos) antes de tocar la música.

Alternativa con precedente directo (VI-Patch): servicio inyectado en SceShellUI y PCM leído del juego
por mdbg. Más piezas (inyector de OnionHEN, transporte por UDP) y 8 canales desde ShellUI tampoco está
probado. Queda como plan B.

Licencia: el código de juego de radio305 es GPL-3.0-or-later; si se reutiliza, el mod sigue siendo GPL-3.0.

## Mod v5: opciones en el juego, vibración y estabilidad (28/12/2026)

### Lo que mostraron los diagnósticos de la v4

- **A veces no arrancaba:** el registro termina en `no se pudo poner el bloque en RWX` y `no se instalo (-1)`.
  El kernel negó el permiso una vez y el mod no reintentaba hasta reabrir el juego.
- **La web no abría:** después de pausas largas (19 h y 2 días: modo reposo) no hay ni un pedido más al
  menú, aunque el mod seguía andando. El puerto quedaba muerto y los errores de `accept` se ignoraban.
  Hipótesis fuerte, sin confirmar en la consola.
- **El volumen subía con el acompañante hablando:** de 267 bajadas, 194 empezaron a menos de 3 s de una
  subida. El juego sube la radio en cada pausa y el mod la seguía; además llegó a aprender el nivel bajo
  como normal (`volvio a su volumen (189 %)`).
- **Microcortes:** con `latencia_ms=6` hubo 3,7 por segundo; con 13, uno cada 20 s.

### Cómo poner opciones dentro del juego

| Vía | Precedente | Resultado |
|---|---|---|
| Pestaña propia en Ajustes | VI-Patch | Descartada: más de 100 parches de código antes de arrancar, sin licencia, choca con otros mods. |
| App en el teléfono del juego | FruitBasket | Descartada: depende de otro mod. |
| Rueda de radio | radio305-ps5 y miami-ytradio (GPL-3.0), probados en 13.60 | **Elegida:** solo cambia punteros de texto y lee botones, sin código nuevo en el juego. |

Regla de seguridad tomada de miami-ytradio: `kernel_proc_copyin` puede escribir más de lo pedido y romper
memoria vecina. En la memoria viva del juego (rueda e imports) se escribe solo con mdbg y se relee.

### Vibración

El juego importa `scePadSetVibration` (`libScePad.sprx`, NID `yFVnOdGxvZY`), GOT calculado en
`0xA3EA7A8`. Se cambia esa entrada por una función nuestra que combina las dos vibraciones; si la
dirección no coincide, se busca en la zona de imports, y si no aparece no se toca nada. No tiene
precedente en los mods revisados: es lo primero que hay que confirmar en la consola.
