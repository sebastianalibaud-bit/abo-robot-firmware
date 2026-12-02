# Abo robot — firmware

Firmware para que el robot **Spotpear ESP32-S3-LCD-1.28-BOX** sea un cuerpo de **Abo**, un asistente de voz personal
de escritorio. El robot escucha, Abo piensa y responde, y el robot habla con la voz de Abo y muestra sus gestos en la
pantalla redonda.

Está basado en [XiaoZhi ESP32](https://github.com/78/xiaozhi-esp32) **v2.0.3** (licencia MIT, ver `LICENSE`), la misma
versión que trae el robot de fábrica. Los README originales de XiaoZhi quedaron en
[README_xiaozhi_en.md](README_xiaozhi_en.md), [README_xiaozhi_zh.md](README_xiaozhi_zh.md) y
[README_xiaozhi_ja.md](README_xiaozhi_ja.md).

## Qué cambia respecto de XiaoZhi

**El robot habla por el cable USB, no por WiFi.** El computador donde corre Abo no acepta conexiones entrantes desde la
red, así que el robot no usa WiFi ni ningún servidor en internet: todo el diálogo viaja por el USB nativo del ESP32-S3
hasta un puente que corre en el computador.

```
robot  --USB (tramas)-->  puente (Python, en el computador)  --WebSocket 127.0.0.1-->  servidor de voz de Abo
```

| Cambio | Dónde |
|---|---|
| Protocolo nuevo por USB-Serial-JTAG, con las mismas tramas que el WebSocket v1 de XiaoZhi | `main/protocols/usb_protocol.cc`, `usb_protocol.h` |
| Opción `CONFIG_ABO_USB_PROTOCOL`: no inicia el WiFi ni consulta OTA | `main/Kconfig.projbuild`, `main/application.cc`, `main/boards/common/wifi_board.cc` |
| El botón y el toque en pantalla no abren la configuración WiFi | `main/boards/sp-esp32-s3-1.28-box/sp-esp32-s3-1.28-box.cc` |
| Configuración de la placa: protocolo USB, consola sin USB y pantalla en español (`es-ES`) | `main/boards/sp-esp32-s3-1.28-box/config.json` |
| Las caras son la gotita de Abo con su resplandor (`abo_emojis/`, generadas por `abo-robot/cara/generar_caras.py`), sobre el fondo oscuro de su panel y sin ícono de WiFi | `main/boards/sp-esp32-s3-1.28-box/abo_emojis/`, `main/CMakeLists.txt`, `main/display/lcd_display.cc` |
| Se quitó la dependencia `espressif2022/image_player` (ya no está en el registro y solo la usa otra placa) | `main/idf_component.yml` |
| Compilación automática solo de esta placa | `.github/workflows/abo-build.yml` |

### Las tramas por USB

```
AB BA | tipo (1 byte) | largo (2 bytes, little-endian) | datos | suma (1 byte)
suma = (tipo + bytes del largo + bytes de los datos) & 0xFF
```

| Tipo | Sentido | Contenido |
|---|---|---|
| `0x01` | ambos | Texto JSON (los mismos mensajes del WebSocket de XiaoZhi) |
| `0x02` | ambos | Audio Opus |
| `0x10` | robot → PC | Abrir conversación (JSON con `device_id`, `client_id`, `version`) |
| `0x11` | robot → PC | Cerrar conversación |
| `0x12` | PC → robot | Conversación abierta |
| `0x13` | PC → robot | Conversación cerrada |
| `0x14` | PC → robot | Latido, cada 2 s: el puente está leyendo |
| `0x20` | robot → PC | Línea de log |

## Compilar

Cada push a `main` compila en GitHub Actions con la imagen `espressif/idf:v5.4.1` y publica `merged-binary.bin` como
versión (`abo-build-N`), junto con su huella SHA-256. No hace falta instalar ESP-IDF en el computador.

Para compilar a mano, con ESP-IDF 5.4:

```bash
python scripts/release.py sp-esp32-s3-1.28-box --name sp-esp32-s3-1.28-box
```

## Grabar

`merged-binary.bin` se graba desde la dirección `0x0`. En modo de grabación el robot se apaga solo a los pocos segundos,
así que conviene grabar en trozos (el proyecto `abo-robot` trae un script que lo hace y verifica cada trozo). Una sola
vez, con `esptool`:

```bash
python -m esptool --chip esp32s3 --port COM3 write-flash 0x0 merged-binary.bin
```

Antes de grabar por primera vez, conviene respaldar la memoria completa (16 MB) con `read-flash`.

## Usar

1. Grabar el firmware y conectar el robot al computador por USB.
2. Correr el puente del proyecto `abo-robot` (`puente/puente_usb.py`), que se conecta al servidor de voz de Abo.
3. Tocar la pantalla o presionar el botón Boot, y hablar.

Sin el puente, el robot enciende y muestra su cara, pero no puede conversar.
