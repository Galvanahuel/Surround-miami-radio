# Mod GTA 6 PS5 para Radio Surround

Un mod que convierta las canciones estereo de gta 6 en la ps5 a 5.1, en lugar de sonar solo en estereo

## Pendientes

- [ ] Medir cuanto vale n = u16 en wp+0x78 del wave player de la radio (decide el proyecto)
- [ ] Crear repo en GitHub y empujar para que Actions compile el .elf
- [ ] Copiar radio-diag.elf al USB y cargarlo con PLDMGR antes de abrir el juego
- [ ] Correr el diagnostico manejando con la radio puesta y bajar diag.log por FTP
- [ ] Probar abrir puerto de audio propio con sceAudioOutOpen param 2 (S16 8CH)
- [ ] Determinar empiricamente el orden de canales del puerto de 8 (tono por canal)
- [ ] Forkear radio305-ps5 como base (GPL-3.0, es el codigo mas limpio y documentado)
- [ ] Verificar la version exacta del juego instalado (debe ser 01.002.001)
- [ ] Bloquear la actualizacion del juego y del firmware antes de empezar
- [ ] Abrir el menu web en el celular y verificar que responde
- [ ] Identificar los 8 canales con los botones de tono y guardar el mapeo
- [ ] Mapear que parlante fisico corresponde a cada indice del puerto de 8
- [ ] Probar mode=wav y ajustar g_rear_mid y rear_ms a oido
- [ ] Evaluar si mode=game suena usable o si hace falta el hook in-game
- [ ] Si hace falta: implementar el hook de vtable para leer sin cortes
- [ ] Reimplementar ducking y pausa leyendo estado del juego
- [ ] Leer el bloque de estado del menu web y anotar puerto, canales y bloques enviados
- [ ] Probar la sonda con el juego CERRADO, para aislar si la consola silencia el proceso de fondo
- [ ] Verificar en Ajustes que la salida sea HDMI, Linear PCM y 5.1 o 7.1
- [ ] Mandar /data/radio-surround/surround.log (no radio-diag.log, que es del diagnostico viejo)
- [ ] Si el payload suelto no puede sacar audio, abrir el puerto desde SceShellUI como hace VI-Patch
- [ ] Apagar la consola del todo antes de probar el build nuevo: la instancia vieja sigue viva
- [ ] Verificar en el menu que el campo build coincida con el .elf recien cargado
- [ ] Probar el altavoz del mando en el menu: si suena, el problema es solo el ruteo al HDMI
- [ ] Barrer las 8 combinaciones de puerto del menu con la sonda encendida y anotar cual suena
- [ ] Averiguar que significa el error 0x80D11BFF de sceAudioOutExConfigureOutput
- [ ] Si ninguna combinacion suena, inyectar en SceShellUI como hace VI-Patch
- [ ] Cargar el build nuevo y mandar el log con el boton Ver el log del menu
- [ ] Averiguar por que sceUserServiceGetInitialUser devuelve uid=-1
- [ ] Probar una combinacion por carga de payload (cerrar el mod entre prueba y prueba)
- [ ] Entender por que el puerto de 8 canales abre en un arranque y falla en el siguiente
- [ ] Compilar la app Surround Test en GitHub Actions y bajar el artefacto SurroundTest
- [ ] Copiar SurroundTest a /data/homebrew y abrirla desde el Homebrew Launcher de websrv
- [ ] Probar en la app el tono por S16 estereo: confirma si un proceso lanzado como app saca audio
- [ ] Probar en la app S16 8 canales y anotar cuantos canales informa la salida del sistema
- [ ] Recorrer los 8 indices con la prueba de parlantes y anotar que parlante es cada uno
- [ ] Comparar el orden de S16 8CH contra S16 8CH STD y guardar el mapa correcto
- [ ] Reproducir un FLAC o WAV de 6 canales para verificar surround discreto real
- [ ] Probar install-icon.elf (tile propio, experimental) y anotar si el icono lanza la app
- [ ] Bajar el artefacto SurroundTest-PPSA99515 de GitHub Actions y descomprimir PPSA99515.zip
- [ ] Copiar la carpeta PPSA99515 a /data/homebrew y abrir Surround Test desde el menu (ShadowMount+)
- [ ] Si da CE-107750-0, poner la carpeta PPSA99515 en permisos 777 por FTP
- [ ] Copiar musica a /data/homebrew/PPSA99515/music (o listarla en music/index.txt)
- [ ] Probar la 0.3 de Surround Test desde la raiz del pendrive (corrige el crash al abrir)
- [ ] Si la 0.3 se cae, mandar /data/surround-test (crash.txt, log.txt) y el debug.log de ShadowMount+
- [ ] Copiar musica a PPSA99515/music en el pendrive (o listarla en music/index.txt)
- [ ] Probar la 0.4: que la musica aparezca sola, sin index.txt (mirar elevacion en system.txt)
- [ ] Probar en la 0.4 el altavoz del mando (fila M en Parlantes y opcion en Mezcla)
- [ ] Configurar los traseros como large en el receiver o probarlos con el tono de 120 Hz
- [ ] Convertir shadows.mp3 (es un M4A/AAC) a MP3 o FLAC
- [ ] Decidir si la app debe reproducir M4A/AAC (libfaad de pacbrew + demuxer MP4)
- [ ] Mod: sonda en el juego (bloque, hilo propio y puerto 8ch con un tono por los traseros)
- [ ] Mod: capturar la radio sintonizada en el hook y sumar centro y traseros con retardo
- [ ] Mod: menu web para ganancias, retardo y modo sumar o reemplazar
- [ ] Mod: probar que pasa con la pausa, el ducking y al bajar del auto
- [ ] Bajar el artefacto radio-surround de Actions y cargar radio-surround.elf con PLDMGR
- [ ] Abrir GTA VI y confirmar el pitido por los traseros (puerto de 8 canales dentro del juego)
- [ ] Manejar con la radio puesta y mandar estado.txt y surround.log de /data/radio-surround
- [ ] Ajustar retardo_ms y ganancias de config.txt a oido (se relee solo con el juego abierto)
- [ ] Mod: seguir el volumen de musica del juego en los traseros (hoy en sumar no lo sigue)
- [ ] Mod v2: reiniciar la consola, cargar el elf nuevo y abrir http://IP-PS5:8080 en el celular
- [ ] Mod v2: confirmar que los traseros ya no suenan con eco (latencia 13 ms, retardo 0)
- [ ] Mod v2: probar mezcla todos/envolvente y modo sumar/reemplazar desde el menu web
- [ ] App: escaner de musica (payload propio via elfldr) para la carpeta y el USB
- [ ] App: carpetas extra a escanear (carpetas.txt y opcion en la app)
- [ ] App: mandar system.txt y log.txt de la 0.4 para ver por que no detecta la musica
- [ ] App 0.5: confirmar que el escaner encuentra la musica sola (carpeta de datos y USB)
- [ ] App 0.5: probar agregar y quitar carpetas del USB en la pagina Carpetas
- [ ] App 0.5: si el escaner no responde, cargar music-scan.elf con PLDMGR y mandar status.txt
- [ ] Controlar volumen de la radio
- [ ] Arreglar radio encendiendose sola/error de deteccion de radio apagada
- [ ] Disminuir volumen cuando habla presentador/compañero en vehiculo.
- [ ] Mod v3: reiniciar la consola, cargar el elf nuevo y elegir el volumen en el menu (anotar el numero)
- [ ] Mod v3: cerrar y reabrir el juego sin tocar PLDMGR y confirmar que el mod vuelve solo
- [ ] Mod v3: apagar la radio y manejar unos minutos para confirmar que no se enciende sola
- [ ] Mod v3: confirmar que la musica baja cuando habla un acompanante o el locutor
- [ ] Mod v3: si no baja con los dialogos, mandar surround.log, estado.txt y mezcla.bin
- [ ] App 0.6: probar M4A/AAC, OGG y Opus (We Live And Die In The Shadows ya deberia sonar)
- [ ] App 0.6: ver si aparecen los temas de Portal 2; si no, mandar tracks.txt y biblioteca.txt

## Completadas

- [x] Investigar viabilidad de solo convertir las canciones, no todo el audio
- [x] Investigar la forma en la que se crean los mods para gta 6 de ps5
