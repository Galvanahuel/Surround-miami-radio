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
   formato que sonó en la app Surround Test, y saca el centro y los traseros con el upmix de la app:
   el mid retardado ± el side, con retardo Haas.
3. **El payload** instala todo sin frenar el juego, con el bootstrap de radio305: el propio hilo de
   audio del juego llama a su `mmap`. Después queda vigilando cada 20 ms si estás en un vehículo y
   qué emisora está sintonizada. Si el payload muere, el hook deja de capturar solo a los pocos
   segundos y el juego suena como siempre.

En modo `sumar`, los frontales siguen siendo los del juego, con su volumen, la pausa y el ducking
en los diálogos. El mod solo agrega centro y traseros. Si el puerto no llega a abrir, no se pierde
nada.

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

## Archivos en la consola (`/data/radio-surround`)

| Archivo | Qué es |
|---|---|
| `config.txt` | La configuración. Se crea la primera vez y se relee sola cada 2 s, así que se puede editar por FTP con el juego abierto. |
| `estado.txt` | Contadores cada segundo: hook, hilo, `sceAudioOutOpen`, picos por canal. |
| `surround.log` | El log de esta sesión (`surround.prev.log` es el de la anterior). |

### config.txt

| Clave | Por defecto | Qué hace |
|---|---|---|
| `modo` | `sumar` | `sumar`: el juego saca los frontales y el mod agrega el resto. `reemplazar`: se silencia la radio del juego y el mod saca los 6 canales (se pierden el ducking y el volumen del juego). |
| `volumen` | 0.8 | Ganancia general del mod. |
| `frontales`, `centro`, `lfe`, `laterales`, `traseros` | 1.0, 0.8, 0.0, 0.9, 0.9 | Ganancia por canal. `frontales` solo se usa en `reemplazar`. |
| `retardo_ms` | 15 | Retardo de los traseros. Si la música parece venir de atrás, subilo; si suena con eco, bajalo. |
| `latencia_ms` | 21 | Audio que se junta antes de sonar. Si hay cortes, subilo. |
| `tono_ms` | 400 | El pitido de prueba al abrir el puerto (0 = sin pitido). |
| `mapa` | `0,1,2,3,4,5,6,7` | Canal lógico → índice físico, en el orden FL,FR,C,LFE,SL,SR,BL,BR (el de la app Surround Test). |
| `exigir_radio` | 0 | 1 = capturar solo si `radio_mgr+0x1008` dice radio encendida (ese dato todavía no está confirmado). |
| `apagar` | 0 | 1 = apaga el mod en caliente. |

## Si algo falla

Mandá `estado.txt` y `surround.log`. Lo que más importa del estado:

- `[hilo] creado` y `sceAudioOutOpen 0x2000xxxx`: el puerto abrió. Si dice `fallo` o un código
  `0x8026xxxx`, el juego no dejó abrir un puerto más, y eso descarta este camino.
- `[hook] ticks capturados` tiene que subir mientras manejás con la radio puesta. Si `de la emisora`
  sube pero `ticks` no, el wave player de la radio es de otro emisor.
- `picos por indice`: qué canales físicos reciben señal.

## Compilar

Lo compila GitHub Actions (artefacto `radio-surround`). A mano:

```
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make -C mod test   # el hook y el upmix reales contra un wave player simulado, en la PC
make -C mod
```

## Licencia y créditos

GPL-3.0-or-later (`LICENSE`). Del código de ZackBeal/radio305-ps5 (GPL-3.0): el bootstrap
`ingame/boot.s` / `boot_bin.h` (sin cambios), la receta de la imagen plana y las direcciones de
01.002.001 de su export de firmas. La idea de que el audio salga de un proceso con cupo de audio
viene de ZiZc3/VI-Patch.
