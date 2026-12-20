# radio-diag — instrucciones

Payload de **solo lectura** para GTA VI (PPSA38500 v01.002.001) en PS5 con jailbreak.
Pensado para cargarse con **PLDMGR** desde USB, antes de arrancar el juego.

No escribe nada en la memoria del juego, no usa ptrace y no frena el proceso. El peor
caso realista es que no encuentre nada y el log salga vacío.

## Qué responde

1. **Cuántos canales expone el wave player de la radio** (`u16` en `this+0x78`).
   Este es el número que decide el proyecto.
2. Si el mixer del juego **ya tiene audio** en los buffers de canal más allá de L y R
   (mide pico y nivel medio de cada buffer).
3. Los índices de buffer que usa cada canal, y un volcado del objeto para encontrar
   otros campos más adelante.

## Cómo se comporta el payload

Está hecho para el orden de PLDMGR: **payload primero, juego después**.

1. Al cargarse, toma un candado en el puerto `47993`. Si ya hay una copia corriendo,
   la segunda sale sola sin pisar nada (PLDMGR no frena los payloads ya activos).
2. Busca un USB escribible y, si lo encuentra, copia el log ahí periódicamente.
3. Queda **esperando** a que aparezca el proceso del juego, consultando una vez por
   segundo. Podés tomarte el tiempo que quieras para arrancar GTA VI.
4. Cuando lo detecta, resuelve la base del módulo, verifica el build y muestrea.
5. Si cerrás el juego, vuelve a esperar. Sigue vivo hasta reposo o apagado.

## Pasos

1. Copiá `radio-diag.elf` al USB, en la carpeta de payloads de PLDMGR.
2. Arrancá PLDMGR y cargá `radio-diag.elf`.
3. **Ahora** arrancá GTA VI y cargá la partida.
4. **Subite a un vehículo y prendé la radio.** Dejá sonar música de verdad: si la radio
   está en silencio, los buffers miden cero y la corrida no sirve.
5. Manejá unos 5 minutos con la radio puesta. Por defecto toma 150 muestras cada 2 s.
6. Sacá los archivos:
   - **Si el USB fue detectado** (el log lo dice en la primera línea): quedan en la raíz
     del USB como `radio-diag.log` y `radio-diag-wp.bin`. Sacá el USB y listo.
   - Si no: `/data/radio-diag/diag.log` y `/data/radio-diag/wp_dump.bin`, por FTP.

Pasámelos y con eso armo el mod.

## Si no encuentra nada

El escaneo busca objetos alrededor del pool del mixer. Si el log dice
`sin wave players` en todas las muestras, podés ampliar el rango sin recompilar,
creando `/data/radio-diag/diag.txt`:

```
# bytes a escanear hacia atras y adelante del pool (default 256 MiB)
scan_back=0x40000000
scan_fwd=0x40000000

# o un rango absoluto, si sabemos dónde mirar
#scan_lo=0x900000000
#scan_hi=0xA00000000

period_ms=2000
samples=150
mirror=10
```

Volvé a cargar el payload después de editarlo. Si aun así no aparece nada, mandame
igual el log: las líneas de `escaneo [...]` me dicen qué rangos eran legibles, y con
eso ajusto la búsqueda.

## Qué mirar vos mismo en el log

Buscá esta línea:

```
      canales (+0x78) = N      <<<< EL NUMERO QUE BUSCAMOS
```

- **N = 2** → la radio llega como estéreo. Hay que ensancharla (ruta A) o abrir
  nuestro propio puerto de audio (ruta B).
- **N > 2** → excelente: el wave player ya es multicanal y los mods actuales están
  desperdiciando los canales extra escribiendo L/R alternado. El arreglo es mucho
  más chico de lo que pensábamos.

Y en las líneas `chN buffer ... pico=`, si los canales 2 en adelante tienen pico 0,
el juego no está poniendo nada ahí; si tienen contenido, ya hay surround río arriba.

## Compilar

Necesita el SDK de payloads (clang-18 + lld-18), que no corre en Windows nativo:

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make
```

Genera `radio-diag.elf`. Ver la nota del proyecto sobre cómo montar el toolchain.
