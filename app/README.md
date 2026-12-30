# Surround Test

App nativa para PS5 que reproduce música y señales de prueba por **todos los
parlantes** del sistema (5.1 / 7.1 por HDMI), con un menú en pantalla que se maneja
con el mando. Sirve para comprobar, antes de volver al mod de GTA VI, que un proceso
puede sacar audio multicanal y en qué orden quedan los canales. Desde la 0.8 también
reproduce el **sonido de videos de YouTube y radios de internet**, con la misma mezcla.

Pensado para firmware 13.60 con etaHEN + kstuff + ShadowMount+. La parte en línea (0.8)
**todavía no se probó en la consola**.

## Cómo está hecha

Igual que los homebrew que se instalan solos en el menú (ProsperoStore, OliSe Player,
Stella PS5): es una carpeta `PPSA99515/` con `eboot.bin` firmado, `sce_module/libc.prx`
y `sce_sys/` (`param.json` e `icon0.png`). ShadowMount+ la encuentra en la raíz del
pendrive (o en `/data/homebrew/`), la registra y aparece en el menú principal como
cualquier juego.

La carpeta la arma la plantilla
[ps5-native-app-boilerplate](https://github.com/BlackBearRevived/ps5-native-app-boilerplate)
(la base de ProsperoStore), fijada en un commit en `tools/build_native.sh`. Lo demás
sigue a OliSe Player, un reproductor de música hecho con la misma plantilla:
- La pantalla va por **VideoOut directo** (`src/video.c`), como la plantilla: el video
  de SDL no funciona dentro de una app instalada.
- **SDL2** de pacbrew solo para el mando, los eventos y el reloj.
- El audio va por **`sceAudioOut` directo** (`src/audio.c`), porque el backend de audio
  de SDL solo abre mono o estéreo.
- La app no sale sola: volver de `main` cuelga una app nativa (lo dice la plantilla).
  Se cierra con el botón PS.

## Instalación (con pendrive, sin FTP)

1. Bajá el artefacto **`SurroundTest-PPSA99515`** de la última ejecución de GitHub
   Actions. Adentro viene `PPSA99515.zip`; descomprimilo y queda la carpeta `PPSA99515/`.
2. Copiá la carpeta `PPSA99515` entera a la **raíz del pendrive**, de modo que quede
   `PPSA99515/eboot.bin` en la raíz (no una carpeta más adentro).
3. Conectá el pendrive a la consola. ShadowMount+ la detecta ("Instalando: Surround
   Test") y aparece en el menú principal. Abrila como cualquier juego. El pendrive
   tiene que quedar conectado: la app corre desde ahí.

**Actualizar a una versión nueva:** reemplazá la carpeta `PPSA99515` del pendrive por la
nueva y volvé a conectarlo.

Así está probado: con la 0.2, ShadowMount+ la instaló desde `/mnt/usb0/PPSA99515` y la
abrió (su `debug.log`: "Installed NEW!", "game started").

**Moverla a la consola (`/data/homebrew`).** En el `debug.log` que mandaste, el
explorador de archivos hizo la mudanza a través de ShadowMount+ ("async game source
move"): el primer intento falló con *File exists* (ya había una carpeta `PPSA99515` en
`/data/homebrew`), el segundo terminó, ShadowMount+ borró el enlace al pendrive y después
no volvió a registrar la copia nueva. Hasta que la app arranque bien conviene dejarla en
el pendrive. Si más adelante la querés en la consola, borrá primero cualquier
`/data/homebrew/PPSA99515` viejo, copiala ahí y mirá `/data/shadowmount/debug.log`.

**"Permisos 777"** no es una carpeta: es un permiso de los archivos (lectura, escritura y
ejecución para todos). Solo importa si la consola muestra el error **CE-107750-0** al
abrirla. Desde el pendrive no pasó: la 0.2 arrancó (se cayó adentro, que es otra cosa).

Si no aparece en el menú, mirá `/data/shadowmount/debug.log`.

### Música

La app busca sola archivos **MP3, M4A/AAC, OGG, Opus, FLAC, WAV y AIFF**, con todas las
subcarpetas, en:
- la carpeta **`music/`** de la app (`PPSA99515/music/`);
- las carpetas de la página **Carpetas**. Por defecto son `/data/surround-test/music` y
  los dos primeros USB **enteros** (`/mnt/usb0` y `/mnt/usb1`). Ahí aparecen también los
  USB y discos conectados y sus carpetas: con **X** agregás o quitás una (por ejemplo,
  solo `/mnt/usb0/Musica`) y la búsqueda se hace de nuevo. La lista se guarda en
  `/data/surround-test/carpetas.txt`, que también se puede editar a mano (una carpeta
  por línea).

Se saltean las carpetas ocultas y las de sistema. De las de juegos o apps (`PPSA01234`,
`CUSA01234`) se mira solo la música suelta y su carpeta `music`, así que un USB con juegos no
demora la búsqueda. (Hasta la 0.6 se salteaban enteras, incluida `PPSA99515/music`.) Un tema que
está en dos carpetas elegidas se cuenta una sola vez. Hay un tope
de 25 s y 2000 pistas. Cualquier frecuencia sirve (se resamplea a 48 kHz). Un FLAC o
WAV de **6 u 8 canales** se reproduce con sus canales originales: es la mejor prueba de
surround real.

El formato se reconoce por el contenido, no por la extensión: un WAV o FLAC renombrado
a `.mp3` suena igual, y también un M4A que diga `.mp3`, como `shadows.mp3`. No se
reproducen, y la app lo avisa: M4A sin pérdida (ALAC), M4A protegido, WMA, APE, WavPack y
DSD. Hay que convertirlos a FLAC, MP3 o M4A (AAC).

Si enchufás un USB con la app abierta, la búsqueda se repite sola.

**CD de audio:** la PS5 no lee CD. Sony lo tiene en su lista de discos no compatibles, así
que ninguna app puede reproducirlos. Hay que pasar el disco a FLAC o MP3 en una PC.

**Cómo busca sin poder listar carpetas.** Dentro de su sandbox, una app puede abrir
archivos pero no **listar** carpetas (`EPERM`; en la 0.3 pasó con `/app0`, `/data` y
`/mnt/usb0`). Desde la 0.5 la app trae su propio escáner, **`music-scan.elf`**: un
payload chico que la app le manda al cargador de payloads de la consola
(`127.0.0.1:9021`), como hace ProsperoStore con su `store-worker.elf`. El escáner corre
fuera del sandbox, recorre las carpetas y deja la lista en
`/data/surround-test/biblioteca.txt`. La app la lee y abre cada archivo por su ruta.
Mientras busca, la app muestra la última lista conocida.

Si el cargador no contesta (la página Carpetas lo dice), cargá **`music-scan.elf`** a
mano con PLDMGR, con la app abierta o no. El artefacto lo trae suelto, junto al zip, y
también está en la carpeta de la app. La app ve la lista nueva sola en menos de un segundo.

Antes de eso la app prueba lo de OliSe Player: el "jailbreak a pedido" de etaHEN y la
elevación de la plantilla con `lapy.elf`. Si alguno funciona, la app recorre las
carpetas ella misma, sin escáner. `system.txt` y `status.txt` dicen qué camino se usó:
`elevacion (lapy.elf)` y `escaner: pedido N...`. El respaldo de `music/index.txt` (un
nombre por línea) sigue funcionando para la carpeta de la app.

## Uso

| Botón | Qué hace |
|---|---|
| L1 / R1 | Cambiar de página |
| Arriba / Abajo | Moverse |
| Izquierda / Derecha | Cambiar el valor de la fila |
| X | Acción de la fila |
| Triángulo | Cambiar la señal de prueba (tono 440 Hz, tono 60 Hz, ruido rosa, tono 120 Hz) |
| PS | Salir (cerrar la app desde el menú de la consola) |

**Parlantes:** una fila por índice físico del puerto. X hace sonar la señal solo por
ese índice; cuadrado los recorre todos solos (1,5 s cada uno); círculo para. Así
anotás qué parlante es cada índice. Para el subwoofer usá el tono de 60 Hz: el
receiver filtra el LFE y un tono de 440 Hz casi no se oye ahí.

**El tono de 60 Hz no suena en los traseros, y no es la app:** la app lo manda igual a
cualquier índice. Lo decide el receiver: si los parlantes traseros están configurados
como "chicos" (small), el receiver les saca los graves por debajo del corte (80-120 Hz)
y los manda al subwoofer. Por eso, con el tono de 60 Hz en un trasero, lo que suena es el
sub. Para que suenen los traseros, configurarlos como "grandes" (large) en el receiver, o
probar con el **tono de 120 Hz**, que queda por encima del corte típico.

La última fila, **Altavoz del mando**, hace sonar la señal en el parlante del
DualSense (puerto `PADSPK`, mono, con el usuario en primer plano).

**Música:** X reproduce, círculo para, L2/R2 pista anterior o siguiente, cuadrado busca
de nuevo. La prueba de parlantes pausa la música mientras suena.

**En línea:** ver la sección siguiente.

**Carpetas:** arriba, las carpetas donde se busca (`[x]`) con cuántas pistas encontró
cada una. Abajo, los USB y discos conectados y sus carpetas (`[ ]`). X agrega o quita
una carpeta y vuelve a buscar; cuadrado busca de nuevo.

**Mezcla:** modo de mezcla para archivos estéreo (Original = solo frontales; Upmix
matriz = mid/side con retardo Haas a los surround; Todos los parlantes = copia a
todos), volumen, retardo, ganancia y silencio por canal, el **altavoz del mando**
(apagado, mezcla mono, canal central o surround) con su volumen, y el **mapa** de cada
canal lógico al índice físico.

**Puerto:** formato (S16 o float, en estéreo, 8 canales u 8 canales STD), usuario
(sistema `0xFF` o el usuario en primer plano), reabrir el puerto y guardar la
configuración. Al reabrir, la app abre primero el puerto nuevo y recién después cierra
el viejo: si el nuevo no abre, el viejo sigue sonando y aparece un aviso para guardar
y reiniciar la app.

Arriba de todo se ve el estado del puerto y lo que informa
`sceAudioOutGetPortState`: **cuántos canales tiene la salida real** (2, 6 u 8). Abajo,
un vúmetro por canal físico con lo que se está mandando.

## En línea: YouTube y radios

Solo el sonido, sin la imagen del video. Lo que suena pasa por el mismo motor que la
música: modo de mezcla, ganancias, retardo, mapa y altavoz del mando funcionan igual, y
se pueden cambiar mientras suena. Un video con pista 5.1 suena con sus 6 canales.

En la página **En línea** se puede buscar en YouTube, buscar radios por nombre, elegir
radios por país o género, abrir un enlace (video, lista de YouTube, radio o archivo de
audio) y ver los favoritos.

| Botón | En el menú y las listas | En el teclado |
|---|---|---|
| X | Elegir / reproducir | Escribir la letra |
| Cuadrado | Parar | Borrar |
| Triángulo | Agregar o quitar de favoritos | Espacio |
| Círculo | Volver al menú | Cancelar |
| L2 / R2 | Anterior / siguiente | |
| L1 / R1 | Cambiar de página | Mayúsculas |
| Options | | Buscar |

Al terminar un video sigue el próximo de la lista.

**Desde el celular** es más cómodo: en la misma red, abrí la dirección que muestra la
página En línea (`http://IP-DE-LA-PS5:8090`). Ahí se escribe o se pega el enlace, se elige
de la lista y se cambian volumen, mezcla y altavoz del mando. Solo atiende en la red local
y no tiene contraseña: cualquiera conectado a esa red puede usarla.

Qué anda y qué no:
- **YouTube** no ofrece esto oficialmente: la app pide lo mismo que piden sus propias apps,
  sin cuenta. Si YouTube cambia algo puede dejar de andar hasta que se actualice. No abre
  videos privados, con edad restringida ni de pago. Cada canción se pide con una sesión de
  visitante anónima, como hacen ProsperoTube y otros: sin ella YouTube contesta "confirmá que
  no sos un bot". Si la rechaza igual, la app pide otra sesión una vez.
- **IPv6:** ese freno es por dirección de internet, y puede tocarle a la IPv4 de la casa y no
  a la IPv6. La app le habla a YouTube por IPv6 si la consola tiene, y si por ahí no contesta
  o la frena, prueba por IPv4. El audio se baja por donde se pidió el enlace, porque solo
  sirve desde esa dirección. Si las dos están frenadas, lo avisa y deja de insistir. Las
  radios siguen por IPv4, como siempre.
- **Radios:** MP3, AAC, Ogg Vorbis y Opus, por HTTP o HTTPS, y HLS (`.m3u8`). El
  catálogo es el público de radio-browser.info. Si una radio se corta, la app vuelve a
  conectarse.
- **Con protección (DRM) no:** Spotify, Netflix, etc.

Cómo está hecho: `src/net/` (C++ con libcurl) busca y descarga; `src/stream.c` decodifica
en otro hilo y guarda hasta 12 s por adelantado; `src/audio.c` lee de ahí en vez de un
archivo. `log.txt` cuenta cada paso (líneas `en linea`, `youtube`, `yt` y `radios`).
La memoria sale de un bloque propio de 128 MB (`src/heap.c`); las líneas `memoria` dicen
cuánto se usa antes y después de cada búsqueda. De una lista se cargan hasta 300 temas.

## Archivos de diagnóstico

Con la app abierta se leen desde la PC, sin el mod: `http://IP-DE-LA-PS5:8090/registro/log.txt`
(también `log.prev.txt`, `crash.txt`, `crash.prev.txt` y `system.txt`). Como la página del
celular, cualquiera en la red de la casa puede verlos.

Van a **`/data/surround-test/`** (si la app no puede escribir ahí, a su propio
`/download0/surround-test`; la página Puerto muestra cuál usó). Para revisar un
problema, copiá la carpeta entera al pendrive con el explorador de archivos.

| Archivo | Qué tiene |
|---|---|
| `log.txt` | Todo lo que pasó en esta ejecución, con los segundos desde el arranque en cada línea. |
| `log.prev.txt` | El log de la ejecución anterior (se rota al arrancar). |
| `system.txt` | Foto del arranque: carpeta de la app y de datos, VideoOut (qué paso falló y con qué código), versión de SDL, mandos, memoria directa, si se pueden listar carpetas, qué rutas existen y el estado del audio al arrancar. |
| `status.txt` | El estado completo, reescrito cada 2 s: puerto, `GetPortState`, bloques y fallos, picos por canal, lo que suena, último error y la configuración en uso. Si la app se cuelga, queda el último. |
| `tracks.txt` | Qué carpetas de música se probaron, con qué resultado (y el `errno` si falló) y la lista final de pistas. |
| `carpetas.txt` | Las carpetas donde se busca música (página Carpetas). |
| `escaneo.txt` | Cada carpeta que recorrió o salteó el escáner, con cuánta música y cuántos otros archivos tenía. Si falta un tema, acá se ve por qué. |
| `biblioteca.txt` | La lista que dejó el escáner: las pistas y, en líneas con `#`, cuántas encontró en cada carpeta. |
| `disponibles.txt` | Los USB y discos que vio el escáner, con sus carpetas de primer nivel. |
| `crash.txt` | Solo si la app se cae: señal, dirección de la falla, registros `rip`/`rsp`/`rbp` y el último paso del arranque. Al abrir la app de nuevo pasa a `crash.prev.txt`. |
| `config.txt` | La configuración guardada. |
| `favoritos.txt` | Los favoritos de la página En línea, uno por línea. |

El informe de crash es un port a C del ejemplo `crash-report` de la plantilla, en la
versión de ProsperoStore: el manejador de señales no reserva memoria ni usa stdio.
ShadowMount+ también anota la caída en su `debug.log` (`[MDBG] game error`, con `RIP`).

**La app nunca escribe a stdout/stderr** (nada de `printf`). En la 0.2 la primera línea
del log iba también a stdout y ahí se caía: `crash.txt` y el `debug.log` de ShadowMount+
dan `SIGSEGV` con `RIP 0x4005e7`, y reproduciendo el enlace de la plantilla esa dirección
cae dentro de `lg()`. stdout no está inicializado en una app nativa de esta plantilla (su
propio código nunca usa `printf`). Desde la 0.3, `tools/check_imports.py` corre en cada
build: hace fallar la compilación si algo importa `stdout`, y si algún import de
`libc` no existe en el `libc.prx` de la plantilla. La lista de imports queda en
`dist/imports.txt`.

## Plan de prueba, en orden

1. **Puerto → Formato: S16 estéreo → Aplicar.** Parlantes → X en el índice 0. Si
   **esto suena**, el proceso saca audio y el problema anterior era la forma de lanzar.
   Si no suena ni así, probá Usuario: en primer plano → Aplicar.
2. **Formato: S16 8 canales → Aplicar.** Mirá la línea "Salida del sistema": si dice
   2 canales, la consola está mezclando a estéreo (revisá Ajustes → Sonido → Salida de
   audio: HDMI, Linear PCM, 5.1 o 7.1).
3. Parlantes → cuadrado. Anotá qué parlante suena en cada índice.
4. Si el orden no coincide con las etiquetas, probá **S16 8 canales STD** (cambia el
   lugar de los pares 4-5 y 6-7) o corregí el mapa en Mezcla. Guardá.
   Si en S16 8 canales no suena nada pero en estéreo sí, probá **Float 8 canales**.
5. Música → reproducí un archivo estéreo en modo Upmix matriz, y uno de 6 canales si
   tenés.

## Compilar

Lo hace GitHub Actions en cada push (`.github/workflows/build.yml`). A mano, en Linux
o WSL con clang-18, lld-18, ninja, python3, git, curl y wget:

```
make -C app          # dist/PPSA99515/ y dist/PPSA99515.zip
make -C app test     # pruebas en la PC
```

La primera vez baja la plantilla, el SDK de ps5-payload-dev y los paquetes de pacbrew
(unos 350 MB, quedan en `app/build/`).

## Qué está verificado y qué no

Verificado leyendo el código fuente de proyectos que funcionan en consola:
- El formato de la carpeta y la instalación con ShadowMount+ (ShadowMount+, README y
  `src/sm_fakelib.c`; ProsperoStore y OliSe Player, README).
- La pantalla por VideoOut (plantilla: `src/demo_renderer.cpp`; OliSe:
  `src/display_native.cpp`).
- SDL2 para el mando en una app nativa, y los shims de libiconv (OliSe: `src/main.cpp`,
  `src/compat_native.c`, `Makefile`).
- El mapa de botones del mando (SDL-PS5: `SDL_ps5joystick.c`; OliSe: `src/app.h`).
- Que todos los fuentes compilan con los flags de la plantilla (`-std=c11 -Wall
  -Wextra`, target `x86_64-sie-ps5`, SDK v0.50) sin warnings, y que cada función `sce*`
  que usa la app existe en los stubs del SDK.

No verificado (sale de emuladores o es inferencia):
- **Que el puerto de 8 canales suene.** Ningún homebrew público abre 8 canales en PS5.
- El orden de canales de `S16 8CH` y `S16 8CH STD`: sale de shadPS4 y fpPS4, no de
  hardware. Por eso la prueba de parlantes trabaja con índices físicos.
- La estructura de `sceAudioOutGetPortState` (shadPS4 / fpPS4).

## Prueba en la PC

`tests/host_test.c` compila el motor de audio real (`audio.c` + `decode.c`) contra
stubs de las funciones `sce*` y verifica, sin consola:
- que la señal de prueba sale solo por el índice elegido y cae con rampa al pararla;
- el resampleo de 44,1 a 48 kHz (frecuencia y nivel);
- el mapeo de un archivo de 6 canales en 8CH y en 8CH STD;
- que al reabrir se abre el nuevo puerto antes de cerrar el viejo, y que si el nuevo
  falla el viejo sigue sonando;
- la salida float;
- que una lista de archivos vacíos no queda en bucle;
- que lo que llega por la red sale por los mismos canales.

`tests/net_test.cpp` prueba la parte en línea contra un servidor en la misma PC
(`tests/net_server.py`): descargas que se cortan, enlaces de YouTube que vencen, radios con
títulos, HLS en vivo y errores. Se corre dos veces, con control de memoria y con control de
carreras entre hilos. **No sale a internet: el YouTube de la prueba es simulado.**
`tests/ui_test.c` corre la app entera sin consola, con el teclado en pantalla y la página
del celular, y deja capturas (artefacto `capturas`).

## Referencias

- BlackBearRevived/ps5-native-app-boilerplate (commit `1b8dc01`): `tools/build.sh`,
  `src/demo_renderer.cpp`, `src/frame_submission.hpp`, `docs/RECIPES.md`,
  `docs/PLATFORM_NOTES.md`, `docs/TROUBLESHOOTING.md`
- Marice/OliSePlayer: `src/main.cpp`, `src/display_native.cpp`, `src/compat_native.c`,
  `src/appdir.cpp`, `src/library.cpp`, `Makefile`
- darkxex/ProsperoStore: `README.md` (instalación, CE-107750-0), `sce_sys/param.json`
- drakmor/ShadowMountPlus: `README.md`, `src/sm_fakelib.c`
- ps5-payload-dev/SDL (rama `release-2.30.x-ps5`): `src/audio/ps5/SDL_ps5audio.{c,h}`,
  `src/joystick/ps5/SDL_ps5joystick.c`
- ps5-payload-dev/sdk v0.50: `target/lib/*.so` (stubs)
- shadPS4: `src/core/libraries/audio/audioout.{h,cpp}`, `audioout_error.h`
- fpPS4: `src/audio/ps4_libsceaudioout.pas`

## Licencias

- `src/elevation/` es el cliente de elevación de ps5-native-app-boilerplate
  (GPL-3.0-or-later) y `lapy.elf` es el helper de PS5-Lapy-JB-Daemon (MIT; la plantilla
  lo empaqueta con `licenses/Lapy-MIT.txt`).

- `src/video.c` adapta código de ps5-native-app-boilerplate, `src/diag.c` porta el
  ejemplo crash-report de su versión en ProsperoStore y `src/compat_native.c` copia
  código de OliSe Player, y `src/heap.c` adapta el de ProsperoLichess, todos GPL-3.0-or-later. La plantilla además aporta el
  arranque y `libc.prx` del `eboot.bin`. Por eso la app compilada queda bajo
  GPL-3.0-or-later.
- `src/net/` queda bajo GPL-3.0-or-later (`src/net/LICENSE`). `yt/` es el cliente de
  YouTube de miami-ytradio (de youtube-tv, BlackBearReloaded), con los cambios anotados en
  cada archivo; `radio_*` e `icy_metadata.*` son de ProsperoRadio; `console_curl.*`, de
  ps5-native-app-boilerplate, con la parte de IPv6 según ProsperoLight (GPL-3.0). `third_party/yyjson/` es MIT (su `LICENSE`).
- libcurl (curl), OpenSSL (Apache-2.0), zlib, zstd y libpsl, enlazados desde los paquetes de
  pacbrew.
- `third_party/dr_wav.h`, `dr_mp3.h`, `dr_flac.h` (mackron/dr_libs): dominio público
  o MIT-0, a elección.
- `third_party/font8x8_basic.h`, `font8x8_ext_latin.h` (dhepper/font8x8): dominio
  público.
- SDL2 (zlib), enlazado estáticamente desde los paquetes de pacbrew.
