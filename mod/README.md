# radio-surround

La radio del auto de GTA VI (PS5, **PPSA38500 v01.002.001**) por todos los parlantes.

## Cómo funciona

Un payload suelto no puede sacar audio en la PS5: no tiene cupo de audio. VI-Patch inyecta su
servicio de parlantes en SceShellUI justamente por eso. El juego sí tiene ese cupo, así que el
mod pone el audio **dentro del juego**:

1. **Hook de la radio.** El slot 0 de la vtable del wave player de radio (la misma técnica que
   radio305) copia el estéreo de la emisora sintonizada a un anillo. En el modo `sumar` no toca el
   audio del juego.
2. **Hilo de salida propio, dentro del juego.** Abre un puerto float de 8 canales, el mismo
   formato que sonó en la app Surround Test, y saca el centro y los traseros con una de las dos
   mezclas de la app: **todos los parlantes** (cada lado igual en los laterales y traseros, por
   defecto) o **envolvente** (matriz mid ± side). El hilo lee el anillo a un ritmo que se ajusta
   solo (±2 %) para mantener fijo el atraso, unos 13 ms. Así los traseros no quedan corridos ni
   suenan con eco.
3. **El payload** instala todo sin frenar el juego, con el bootstrap de radio305: el propio hilo de
   audio del juego llama a su `mmap`. Después queda vigilando cada 20 ms si estás en un vehículo y
   qué emisora está sintonizada. Si el payload muere, el hook deja de capturar solo a los pocos
   segundos y el juego suena como siempre.

En modo `sumar`, los frontales siguen siendo los del juego, con su volumen, la pausa y el ducking
en los diálogos. El mod solo agrega centro y traseros. Si el puerto no llega a abrir, no se pierde
nada.

**Volumen dinámico (v4).** El mod copia la radio antes de que el juego le aplique el volumen, y
nadie publicó dónde guarda el juego ese volumen. Por eso el payload lo **mide**: compara la radio
capturada con los buffers del mixer del juego, encuentra los que ya la tienen a su volumen final y
baja la música del mod en la misma proporción. Solo lee memoria, no toca nada del juego. La baja
tiene que durar unos 0,3 s y verse en la mitad de los buffers, y nunca pasa de −12 dB con
`dialogos=100`. Se activa y desactiva desde el menú. En `reemplazar` no hay nada que medir y no baja.

La v3 lo hacía mal en la consola: si el juego reciclaba un buffer o un tema se apagaba, la medición
se disparaba y la música quedaba baja varios minutos; con un valor infinito, el volumen pasaba a NaN
y el puerto quedaba **mudo hasta bajar del auto**, junto con el resto del sonido. En la v4 cada
lectura se valida, y el código del juego cambia por silencio cualquier muestra inválida antes de
mandarla al puerto (`tests/duck_test.c` y `tests/host_test.c` repiten esos casos).

**Mientras alguien habla (v5).** El juego sube la radio en cada pausa de la conversación, y la v4 la
seguía. Ahora la música vuelve a subir recién después de `espera_dialogo` segundos sin que nadie
hable (4 por defecto), y durante el diálogo no se aprende un nivel normal nuevo.

**Al cerrar el juego (v3).** El payload queda cargado, espera al próximo arranque y se vuelve a
instalar solo, también si el juego se cierra con un error.

## Opciones dentro del juego (v5)

En un vehículo, con la **rueda de radio abierta**:

| Botón | Qué hace |
|---|---|
| △ | Siguiente volumen: Bajo (20), Normal (45), Alto (80), Max (100) y vuelve a empezar. |
| □ | Mezcla: todos los parlantes / envolvente (inmersivo). |
| □ mantenido (0,8 s) | Vibración con la música: sí / no. |

Cómo está cada cosa se lee debajo del nombre de la emisora. Si la rueda no llega a mostrar un
cambio, aparece un aviso de la consola. Los nombres vuelven a ser los originales al bajar del
vehículo. Se desactiva con `rueda=0` o desde el menú web; conviene hacerlo si usás otro mod que
también escriba en la rueda (radio305, miami-ytradio).

## Vibración del mando (v5)

El mando sigue los golpes del canal del subwoofer. La vibración propia del juego (choques, disparos)
no se pierde: en cada momento gana la más fuerte. No depende del volumen ni del balance del
subwoofer, así que funciona aunque `lfe` esté en 0. Se regula con `vibracion` y `vibracion_nivel`.

## Lo que se levanta solo (v5)

- **El menú web** se vuelve a abrir si la consola estuvo en reposo, si el puerto da error o si el mod
  no logra visitarse a sí mismo. Si otro programa tiene el 8080 (el Homebrew Launcher de websrv
  también lo usa), prueba 8081, 8082 y 8083. El aviso de la consola dice cuál quedó.
- **La instalación** se reintenta mientras el juego esté abierto. La v4 se rendía al primer permiso
  negado por el sistema, y había que reabrir el juego.
- **El audio:** si el hilo termina o el puerto queda dando error, se abre otro.
- **El buffer** se agranda solo cuando hay microcortes y se achica después de 5 minutos sin ninguno.
- **Una versión nueva** cargada encima reemplaza a la que estaba corriendo.

## Probarlo

1. Copiá `radio-surround.elf` a la carpeta de payloads y cargalo con PLDMGR, **antes o después** de
   abrir el juego. Aparece el aviso "Radio surround cargado".
2. Abrí GTA VI (modo historia, nunca online). Cuando el juego termina de cargar, aparece el aviso
   "Radio surround instalado en el juego" y **suena un pitido corto por el trasero izquierdo y
   después por el derecho**. Ese pitido confirma que el puerto de 8 canales abrió dentro del juego.
3. Subite a un auto con la radio prendida: la música tiene que sonar también por el centro y los
   traseros.

Si usás VI-Patch, cargalo **antes** que este mod: VI-Patch revisa el slot 0 al arrancar y apaga su
parte de radio si ya lo encuentra cambiado.

## Menú desde el celular

Con el payload cargado, abrí en el navegador del celular (en la misma red que la PS5)
**`http://IP-DE-LA-PS5:8080`**. El aviso de la consola trae la dirección exacta (el puerto
puede ser otro, hasta el 8083). Desde ahí, en
tiempo real:

- **Modo:** sumar o reemplazar. **Mezcla:** todos los parlantes o envolvente.
- **Atraso:** `Buffer` (latencia_ms) y `Retardo extra` (retardo_ms). Si escuchás eco, bajá los
  dos. Si hay cortes, subí el buffer.
- **Volumen del mod:** un número de 0 a 100, con botones − y +. 100 es el nivel original de la radio
  y cada paso se nota parecido. El valor inicial es 45.
  Cuatro botones: Bajo 20, Normal 45, Alto 80 y Max 100.
- **Vibración del mando** y **opciones dentro del juego:** activar, desactivar e intensidad.
- **Volumen dinámico:** activado, la música baja cuando habla un acompañante o el locutor. "Cuánto
  baja" al 100 % es lo mismo que el juego.
- Balance por grupo de parlantes, mapa de canales, pitido de prueba y botón de apagado.
- Estado en vivo: si estás en un vehículo, la emisora, si el puerto abrió y los picos de los 8
  canales.

- **Diagnóstico:** los registros del mod y de la app Surround Test, para ver o descargar.

Los cambios se guardan en `config.txt`.

### Diagnóstico por la red

Con el payload cargado, desde cualquier equipo de la misma red (solo lectura, y solo estas dos
carpetas):

| Dirección | Qué devuelve |
|---|---|
| `/api/archivos` | La lista de archivos de `/data/radio-surround` (`mod/`) y `/data/surround-test` (`app/`). |
| `/archivo/mod/surround.log` | Un archivo de esa lista. |
| `/api/state` | El estado en vivo. |
| `/api/medidor` | Lo que midió el volumen dinámico en los últimos dos minutos (binario, `struct trace` en `main.c`). |
| `/api/foto` | Guarda `mezcla.bin`, una muestra del mixer, en cuanto suene la radio. |

### Actualizar a una versión nueva

La parte que vive dentro del juego no se puede reemplazar con el juego abierto. Para pasar de una
versión a otra, **cerrá el juego**, cargá el `.elf` nuevo y abrilo de nuevo. Desde la v5 no hace falta
reiniciar la consola: la instancia vieja se cierra sola. Si cargás una
versión distinta sobre un juego que ya tiene la vieja, el aviso dice "reinicia el juego".

## Archivos en la consola (`/data/radio-surround`)

| Archivo | Qué es |
|---|---|
| `config.txt` | La configuración. Se crea la primera vez y se relee sola cada 2 s. Lo más cómodo es cambiarla desde el menú web. Una config de una versión anterior se migra sola: conserva el modo, el balance y el mapa, y toma el volumen nuevo. |
| `mezcla.bin` | Solo aparece si el mod no encontró el volumen de la radio en el juego, o si se pide con `/api/foto`: una muestra del mixer para analizarla en la PC. |
| `estado.txt` | Contadores cada segundo: hook, hilo, `sceAudioOutOpen`, picos por canal. |
| `surround.log` | El log de esta sesión (`surround.prev.log` es el de la anterior). |

### config.txt

| Clave | Por defecto | Qué hace |
|---|---|---|
| `modo` | `sumar` | `sumar`: el juego saca los frontales y el mod agrega el resto. `reemplazar`: se silencia la radio del juego y el mod saca los 6 canales (se pierden el ducking y el volumen del juego). |
| `mezcla` | `todos` | `todos`: el izquierdo va a los dos parlantes izquierdos de atrás y el derecho a los dos derechos (lo que mejor sonó en la app). `envolvente`: matriz mid ± side, como "Upmix matriz" de la app. |
| `volumen` | 45 | Volumen del mod, de 0 a 100 (100 = nivel original de la radio). |
| `dinamico` | 1 | 1 = bajar la música cuando habla un acompañante o el locutor. |
| `dialogos` | 100 | Cuánto baja la música en los diálogos, en % de lo que baja el juego (0–200). |
| `espera_dialogo` | 4.0 | Segundos sin que nadie hable antes de volver a subir (0–10). |
| `vibracion` | 1 | 1 = el mando vibra al ritmo del subwoofer. |
| `vibracion_nivel` | 60 | Intensidad de la vibración (0–100). |
| `rueda` | 1 | 1 = opciones en la rueda de radio del juego. |
| `frontales`, `centro`, `lfe`, `laterales`, `traseros` | 1.0, 0.8, 0.0, 0.9, 0.9 | Ganancia por canal. `frontales` solo se usa en `reemplazar`. |
| `retardo_ms` | 0 | Retardo extra de laterales y traseros (0–60). Con 0 no hay eco. Subilo solo si la música parece venir de atrás. |
| `latencia_ms` | 13 | Audio que se junta antes de sonar (6–80). Cuanto más bajo, menos atraso. Si hay cortes, subilo. |
| `tono_ms` | 400 | El pitido de prueba al abrir el puerto (0 = sin pitido). |
| `mapa` | `0,1,2,3,4,5,6,7` | Canal lógico → índice físico, en el orden FL,FR,C,LFE,SL,SR,BL,BR (el de la app Surround Test). |
| `exigir_radio` | 1 | 1 = capturar solo si el juego dice que la radio está encendida (`radio_mgr+0x1008`, confirmado con los logs). Con 0, la música puede volver sola con la radio apagada. |
| `apagar` | 0 | 1 = apaga el mod en caliente. |

## Si algo falla

Mandá `estado.txt` y `surround.log`. Lo que más importa del estado:

- `[hilo] creado` y `sceAudioOutOpen 0x2000xxxx`: el puerto abrió. Si dice `fallo` o un código
  `0x8026xxxx`, el juego no dejó abrir un puerto más, y eso descarta este camino.
- `[hook] ticks capturados` tiene que subir mientras manejás con la radio puesta. Si `de la emisora`
  sube pero `ticks` no, el wave player de la radio es de otro emisor.
- `[volumen]`: si dice que el medidor no encontró nada, mandá también `mezcla.bin`.
- `[mando]`: `handle` distinto de 0 y `mandadas` subiendo con música. Si `errores seguidos` sube, el
  mando rechaza la vibración (`rc` dice por qué).
- `[rueda]`: cuántas emisoras encontró y si el refresco en vivo sigue activo.
- `picos por indice`: qué canales físicos reciben señal.

## Compilar

Lo compila GitHub Actions (artefacto `radio-surround`). A mano:

```
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make -C mod -j test   # el código real contra un juego, una consola y una red simulados, en la PC
make -C mod
```

## Licencia y créditos

GPL-3.0-or-later (`LICENSE`). Del código de ZackBeal/radio305-ps5 (GPL-3.0): el bootstrap
`ingame/boot.s` / `boot_bin.h` (sin cambios), la receta de la imagen plana y las direcciones de
01.002.001 de su export de firmas. También de radio305-ps5, pasadas a C en
`wheel.h`: la búsqueda de los nombres de las emisoras y el refresco de la rueda. De
tepaseointenso/miami-ytradio (GPL-3.0): los botones de la rueda y sus símbolos. La idea de que el audio salga de un proceso con cupo de audio
viene de ZiZc3/VI-Patch.
