# Mod GTA 6 PS5 para Radio Surround

Un mod que convierta las canciones estereo de gta 6 en la ps5 a 5.1, en lugar de sonar solo en estereo

## Pendientes

- [ ] Investigar la forma en la que se crean los mods para gta 6 de ps5
- [ ] Investigar viabilidad de solo convertir las canciones, no todo el audio
- [ ] Medir cuanto vale n = u16 en wp+0x78 del wave player de la radio (decide el proyecto)
- [ ] Crear repo en GitHub y empujar para que Actions compile el .elf
- [ ] Copiar radio-diag.elf al USB y cargarlo con PLDMGR antes de abrir el juego
- [ ] Correr el diagnostico manejando con la radio puesta y bajar diag.log por FTP
- [ ] Probar abrir puerto de audio propio con sceAudioOutOpen param 2 (S16 8CH)
- [ ] Determinar empiricamente el orden de canales del puerto de 8 (tono por canal)
- [ ] Forkear radio305-ps5 como base (GPL-3.0, es el codigo mas limpio y documentado)
- [ ] Verificar la version exacta del juego instalado (debe ser 01.002.001)
- [ ] Bloquear la actualizacion del juego y del firmware antes de empezar
- [ ] Escribir payload sonda: abrir puerto 8ch y emitir un tono por canal, uno a la vez
- [ ] Mapear que parlante fisico corresponde a cada indice del puerto de 8
- [ ] Implementar el upmix de estereo a 5.1 (mid al centro, side a traseros)
- [ ] Silenciar la radio propia del juego para que no suene duplicada
- [ ] Reimplementar ducking y pausa leyendo estado del juego

## Completadas
