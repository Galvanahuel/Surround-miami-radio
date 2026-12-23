# Surround Test

App homebrew para PS5 que reproduce música y señales de prueba por **todos los
parlantes** del sistema (5.1 / 7.1 por HDMI), con un menú en pantalla que se maneja
con el mando. Sirve para comprobar, antes de volver al mod de GTA VI, que un proceso
puede sacar audio multicanal y en qué orden quedan los canales.

Pensado para firmware 13.60 con etaHEN + kstuff + websrv. **Todavía no se probó en la consola.**

## Por qué una app y no un payload

El payload suelto abría el puerto de 8 canales, `sceAudioOutOutput` aceptaba los
bloques al ritmo correcto, y **no se oía nada**. La diferencia con los homebrew que sí
suenan (RetroArch, FFplay, Nativehbl, todos con el backend de audio de SDL-PS5, que
abre el puerto exactamente igual: `sceAudioOutOpen(0xFF, MAIN, 0, n, 48000, fmt)`) es
cómo se lanzan. websrv no los carga como payload: arranca una **app de verdad** con el
usuario en primer plano (`sceSystemServiceLaunchApp`) y ejecuta el ELF adentro
(`src/ps5/hbldr.c`). Esta app se lanza de esa forma.

## Instalación

1. Bajá el artefacto `SurroundTest` del workflow de GitHub Actions. Trae:
   - `SurroundTest/` (la app: `surround-test.elf`, `homebrew.js`, `sce_sys/icon0.png`)
   - `install-icon.elf` (opcional, ver más abajo)
2. Copiá la carpeta `SurroundTest` entera a **`/data/homebrew/SurroundTest`** (por FTP),
   o a **`homebrew/SurroundTest`** en la raíz del USB.
3. Con websrv corriendo, abrí el tile **Homebrew Launcher** del menú principal (o
   `http://IP-DE-LA-PS5:8080` desde el celular) y elegí **Surround Test**.

websrv busca apps en `/data/homebrew`, `/mnt/usbN/homebrew` y `/mnt/extN/homebrew`
(`assets/localStore.js`). Si una carpeta tiene `homebrew.js`, lo usa para el título y
para lanzar el ELF con su carpeta como directorio de trabajo.

### Música

Copiá archivos **WAV, MP3 o FLAC** a cualquiera de estas carpetas y tocá cuadrado en
la página Música:

- en el USB: `/surround`, `/music` o `/musica`
- `/data/surround-test/music`
- `music/` dentro de la carpeta de la app

Cualquier frecuencia (se resamplea a 48 kHz). Un FLAC o WAV de **6 u 8 canales** se
reproduce con sus canales originales: es la mejor prueba de surround real.

## Uso

| Botón | Qué hace |
|---|---|
| L1 / R1 | Cambiar de página |
| Arriba / Abajo | Moverse |
| Izquierda / Derecha | Cambiar el valor de la fila |
| X | Acción de la fila |
| Triángulo | Cambiar la señal de prueba (tono 440 Hz, tono 60 Hz, ruido rosa) |

**Parlantes:** una fila por índice físico del puerto. X hace sonar la señal solo por
ese índice; cuadrado los recorre todos solos (1,5 s cada uno); círculo para. Así
anotás qué parlante es cada índice. Para el subwoofer usá el tono de 60 Hz: el
receiver filtra el LFE y un tono de 440 Hz casi no se oye ahí.

**Música:** X reproduce, círculo para, L2/R2 pista anterior o siguiente. La prueba de
parlantes pausa la música mientras suena.

**Mezcla:** modo de mezcla para archivos estéreo (Original = solo frontales; Upmix
matriz = mid/side con retardo Haas a los surround; Todos los parlantes = copia a
todos), volumen, retardo, ganancia y silencio por canal, y el **mapa** de cada canal
lógico al índice físico.

**Puerto:** formato (S16 o float, en estéreo, 8 canales u 8 canales STD), usuario
(sistema `0xFF` o el usuario en primer plano), reabrir el puerto, guardar la
configuración y salir. Al reabrir, la app abre primero el puerto nuevo y recién
después cierra el viejo: si el nuevo no abre, el viejo sigue sonando y aparece un
aviso para guardar y reiniciar la app.

Arriba de todo se ve el estado del puerto y lo que informa
`sceAudioOutGetPortState`: **cuántos canales tiene la salida real** (2, 6 u 8). Abajo,
un vúmetro por canal físico con lo que se está mandando.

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

Todo queda en `/data/surround-test/log.txt` (se puede leer desde
`http://IP-DE-LA-PS5:8080/fs/data/surround-test/log.txt`).

## Icono propio en el menú principal (experimental)

Por defecto la app se abre desde el tile del Homebrew Launcher. `install-icon.elf`
instala además un tile **Surround Test** propio, con el mismo método que usa websrv
para su tile (`install_launcher` en `src/ps5/sys.c`): escribe
`/user/app/FAKE51001/sce_sys/param.json` e `icon0.png` y llama a
`sceAppInstUtilAppInstallTitleDir`.

El tile de websrv abre `http://127.0.0.1:8080`. El nuestro abre
`http://127.0.0.1:8080/hbldr?path=/data/homebrew/SurroundTest/surround-test.elf&cwd=...`,
el mismo endpoint que usa el botón del launcher. **Esto no está probado**: no encontré
ningún homebrew que lance una app con un deeplink a `/hbldr`. Tampoco está claro que
un tile sin ejecutable en `/system_ex/app/FAKE51001` abra su deeplink: el de websrv
se instala igual, sin ejecutable (`install_launcher`), pero comparte el titleId
`FAKE00000` con la app falsa que `hbldr.c` crea al lanzar homebrew. Si al abrir el tile se ve
una página en blanco y la app no arranca, usá el Homebrew Launcher. Necesita que la app
esté en `/data/homebrew/SurroundTest` y que websrv esté corriendo.

Para instalarlo: cargá `install-icon.elf` una vez con PLDMGR o elfldr, como cualquier
payload. Aparece una notificación con el resultado.

## Qué está verificado y qué no

Verificado leyendo el código fuente:
- El lanzamiento como app y el formato de carpeta (websrv: `hbldr.c`, `localStore.js`,
  `homebrew/Wolf4SDL/homebrew.js`).
- La secuencia de audio que funciona en homebrew de PS5 (SDL-PS5: `SDL_ps5audio.c`).
- El mapa de botones del mando (SDL-PS5: `SDL_ps5joystick.c`).
- Que todas las funciones `sce*` que usamos existen en los stubs del SDK.
- Que en PS5 SDL no renombra `main`: la app oculta el splash y sale con
  `sceSystemServiceLoadExec("exit", 0)` ella misma, como `SDL_ps5_main.c`.

No verificado (sale de emuladores o es inferencia):
- **Que el puerto de 8 canales suene.** Ningún homebrew público abre 8 canales en PS5.
- El orden de canales de `S16 8CH` y `S16 8CH STD`: sale de shadPS4 y fpPS4, no de
  hardware. Por eso la prueba de parlantes trabaja con índices físicos.
- La estructura de `sceAudioOutGetPortState` (shadPS4 / fpPS4).
- El tile propio (ver arriba).

## Prueba en la PC

`tests/host_test.c` compila el motor de audio real (`audio.c` + `decode.c`) contra
stubs de las funciones `sce*` y verifica, sin consola:
- que la señal de prueba sale solo por el índice elegido y cae con rampa al pararla;
- el resampleo de 44,1 a 48 kHz (frecuencia y nivel);
- el mapeo de un archivo de 6 canales en 8CH y en 8CH STD;
- que al reabrir se abre el nuevo puerto antes de cerrar el viejo, y que si el nuevo
  falla el viejo sigue sonando;
- la salida float;
- que una lista de archivos vacíos no queda en bucle.

Corre en el CI antes de compilar para la consola. A mano:

```
python tests/make_wavs.py /tmp/wavs
cc -O2 $(sdl2-config --cflags) -o host_test tests/host_test.c src/audio.c src/decode.c -lm -lpthread
./host_test /tmp/wavs
```

## Referencias

- ps5-payload-dev/websrv: `src/ps5/hbldr.c`, `src/ps5/sys.c`, `src/websrv.c`,
  `assets/localStore.js`, `assets/apiClient.js`, `homebrew/Wolf4SDL/`,
  `.github/workflows/wolf4sdl.yml`
- ps5-payload-dev/SDL (rama `release-2.30.x-ps5`): `src/audio/ps5/SDL_ps5audio.{c,h}`,
  `src/joystick/ps5/SDL_ps5joystick.c`, `src/main/ps5/SDL_ps5_main.c`,
  `src/video/ps5/SDL_ps5video.c`
- ps5-payload-dev/sdk: `sce_stubs/`, `samples/install_app/`, `samples/notify/`
- shadPS4: `src/core/libraries/audio/audioout.{h,cpp}`, `audioout_error.h`
- fpPS4: `src/audio/ps4_libsceaudioout.pas`
- OpenOrbis-PS4-Toolchain: `samples/audio-wav/`
- Rufidj/Nativehbl: `main.c` (SDL2 por software en PS5)

## Licencias de terceros

- `third_party/dr_wav.h`, `dr_mp3.h`, `dr_flac.h` (mackron/dr_libs): dominio público
  o MIT-0, a elección.
- `third_party/font8x8_basic.h`, `font8x8_ext_latin.h` (dhepper/font8x8): dominio
  público.
- SDL2 (zlib), enlazado estáticamente desde los paquetes de pacbrew.
