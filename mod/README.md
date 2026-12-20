# radio-surround — instrucciones

Saca audio por los **8 canales** del puerto de audio de la PS5, para que la música te
rodee en vez de salir solo por los frontales.

Un solo `.elf` con **tres modos**, elegidos en `/data/radio-surround/surround.txt`.
El payload crea ese archivo con valores por defecto la primera vez que corre.

## Por qué un solo binario

La sonda y el mod comparten casi todo: abrir el puerto de 8 canales y el mapa de
canales. Hacerlos juntos significa **un solo build y un solo archivo en el USB**, y que
corregir el orden de canales sea editar un `.txt` en vez de recompilar.

## Los tres modos

### `mode=probe` — empezá por acá

Emite un tono de 440 Hz por **un canal a la vez**, 1,5 s cada uno, y anuncia en el log
qué índice está sonando. Vos escuchás y anotás de qué parlante salió cada uno.

No necesita el juego corriendo. Es el modo más seguro y además verifica **la suposición
más grande de todo el proyecto**: que un payload pueda sacar audio por los parlantes.
Si este modo no suena, ningún otro va a funcionar, y lo sabés en dos minutos.

### `mode=wav` — audio limpio

Reproduce WAV propios (**48 kHz, 16 bit, estéreo**) desde `USB/surround` o
`/data/radio-surround/music`, con el upmix a surround. Poné la radio del juego en Off
para no escuchar las dos cosas.

Es el modo que mejor va a sonar. No es la radio de GTA VI, es tu música.

### `mode=game` — el objetivo, pero experimental

Lee la radio del propio juego de los buffers del mixer y la re-renderiza en surround.

**Esperá cortes y chasquidos.** El mixer del juego produce un bloque cada 5,33 ms y un
proceso externo no puede seguir ese ritmo con precisión de muestra. No es tu sistema ni
tu config: es una limitación real de leer desde afuera. Arreglarlo requiere un hook
dentro del juego (un swap de slot de vtable, como hacen VI-Patch y radio305), que es el
próximo escalón del proyecto.

## Pasos

1. Copiá `radio-surround.elf` al USB, en la carpeta de payloads de PLDMGR.
2. Cargalo con PLDMGR. Arranca en `mode=probe` por defecto.
3. Escuchá los 8 tonos y anotá el orden. **Pasame esa lista.**
4. Con eso corrijo el `map=` y ya podés usar `wav` o `game`.

## El archivo de configuración

```
mode=probe

# Mapa canal lógico -> índice físico del puerto de 8.
# Orden: FL,FR,CENTRO,LFE,TRAS_IZQ,TRAS_DER,LAT_IZQ,LAT_DER
map=0,1,2,3,4,5,6,7

g_front=1.0       # frontales
g_center=0.0      # centro: 0 porque empasta la música estéreo
g_lfe=0.0         # LFE: 0 porque el receiver suele gestionar graves solo
g_rear_mid=0.5    # cuánto mid va a los traseros
g_rear_side=0.45  # cuánto side (L-R) va a los traseros: esto da la amplitud
g_side=0.0        # laterales del 7.1 (0 = apagados)
rear_ms=18        # retardo Haas de los traseros
master=0.9        # ganancia final, deja headroom

tone_ms=1500
tone_hz=440
probe_loops=2
```

## Cómo funciona el upmix

No copia el estéreo a los traseros: eso suena a eco, no a envolvente. Hace una matriz:

- `mid = (L+R)/2`, `side = (L-R)/2`
- Frontales: L y R tal cual
- Traseros: `mid` **retardado 18 ms** ± `side`, en contrafase entre sí

El retardo de 18 ms usa el efecto Haas: el oído localiza la fuente por el sonido que
llega primero, así que la imagen frontal se mantiene mientras los traseros llenan el
campo. El `side` en contrafase entre L y R es lo que abre la sensación de amplitud.

Si querés más envolvente, subí `g_rear_mid`. Si suena a eco, bajá `rear_ms`.

## Lo que todavía no sé

Dos cosas que este payload resuelve o descarta en la primera corrida:

1. **Si un payload puede sacar audio por los parlantes.** VI-Patch inyecta su servicio
   de audio dentro de SceShellUI en vez de hacerlo desde el payload, y puede que haya
   un motivo. Si `sceAudioOutOpen` falla, el log lo dice y reintenta en estéreo para
   distinguir "no hay puerto de 8 canales" de "no hay puerto".
2. **El orden de los canales**, que no está documentado en ninguna fuente que revisé.

## Compilar

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make
```

Genera `radio-surround.elf`. El CI del repo compila este y el diagnóstico juntos.
