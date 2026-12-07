<p align="center">
  <img src="docs/abo-logo.png" alt="Abo" width="220">
</p>

<h1 align="center">Abo — robot de escritorio</h1>

<p align="center">
  Un robot pequeño, de pantalla redonda, que le da cuerpo a <b>Abo</b>, mi asistente de voz personal.
</p>

---

## Objetivo

Que Abo, el asistente que vive en mi computador, tenga un cuerpo en el escritorio: que me escuche, me responda con
su voz y su cara, y me muestre de un vistazo la hora, lo que viene en el día, mis tareas y mis recordatorios.

Es un proyecto personal y de juego: se arma de a poco, una idea a la vez.

<p align="center">
  <img src="docs/pantallas.png" alt="Pantallas de Abo: atento, escuchando, hablando y la vista de hoy" width="900">
</p>

## Qué hace

- **Conversa con Abo.** Escucha, Abo piensa y responde con su voz; lo que dice aparece también en la pantalla.
- **Tiene la cara de Abo.** La misma gotita de su ventana, con sus gestos (feliz, pensando, sorprendido…). En reposo
  está vivo: respira, parpadea a destiempo, mira a los lados y se relaja. Tiene gestos con movimiento: baila, asiente,
  niega, se ríe saltando, se marea, se enorgullece, bosteza, cabecea de sueño, salta en alerta y teclea en su notebook.
  Al hablar, los ojos laten con la voz.
- **Clima y hora del día.** Cada rato muestra el clima con un gesto y una línea de texto: paraguas si llueve, bufanda
  si hace frío, lentes de sol si hace calor. Saluda en la mañana, avisa la hora de almuerzo y, si es tarde, se pone
  su antifaz de noche.
- **Vive solo.** Si le pides que baile, baila; si completas una tarea, se enorgullece; si pasa mucho rato sin que le
  hables, bosteza.
- **«Hola ESP».** En reposo atento, basta decir «Hola ESP» y esperar el pitido para que empiece a escuchar. La palabra la
  reconoce el propio chip con WakeNet de Espressif: el audio no sale del robot hasta que se le llama.
- **Un botón para todo** (el robot no tiene pantalla táctil):

  | Botón Boot | Qué hace |
  |---|---|
  | Un clic | Hablar con Abo, o callarlo (deja de escuchar de verdad) |
  | Doble clic, en reposo | Cambia de vista: cara → **Hoy** → **Tareas** → **Notas** → **Reportes** → cara |
  | Apretado largo | **Atento** (espera «Hola ESP») ↔ **mudo** (no escucha nada) |

- **Se ve en qué está.** Un micrófono al lado de Abo: claro (atento), verde (escuchando) o tachado (mudo).
- **La hora, el día y las tareas.** Arriba el reloj; bajo Abo, lo próximo del día; con doble clic, la agenda de hoy
  y las tareas pendientes.
- **Notas y reportes.** Las notas de Abo (las fijadas primero) y el estado de sus reportes. Con «Hola ESP… actualiza
  los reportes», Abo teclea en su notebook mientras se actualizan y al terminar abre la vista con cómo quedó cada uno.
- **Avisos.** Recordatorios, temporizadores y reuniones (10 minutos antes) aparecen en pantalla con su alarma, que
  suena en el robot. Un clic los quita; si no, se van solos a los 5 minutos.
- **Espejo de Abo en el computador.** El robot copia en vivo a la app de escritorio: la misma cara, un sobre celeste
  con los correos sin leer, un globito morado con los mensajes de Teams, y un anillo alrededor de la pantalla redonda
  con lo que falta del temporizador, del pomodoro o de la reunión en curso.
- **«Mutéate».** Responde con pitidos de robot en vez de la voz; «vuelve a hablar» se la devuelve.
- **Luz.** La carcasa se ilumina verde cuando escucha y late entre verde y morado cuando habla. En reposo respira
  lenta en el color de lo pendiente: verde si hay un aviso, celeste si hay correo, morado si hay Teams.

## Cómo funciona

El robot no usa WiFi ni servidores en internet. Se conecta al computador por el **cable USB**, y un programa
pequeño en el computador (el *puente*) lo une con Abo:

```
robot  --USB-->  puente (en el computador)  --->  Abo (en el mismo computador)
```

- La conversación viaja por el USB nativo del ESP32-S3 con las mismas tramas que XiaoZhi usaría por WebSocket.
- El puente le manda al robot la hora, la agenda, las tareas y los avisos de Abo.
- En reposo atento, el robot escucha «Hola ESP» por su cuenta; recién al oírla abre la conversación y manda la voz.

### Las tramas por USB

```
AB BA | tipo (1 byte) | largo (2 bytes, little-endian) | datos | suma (1 byte)
suma = (tipo + bytes del largo + bytes de los datos) & 0xFF
```

| Tipo | Sentido | Contenido |
|---|---|---|
| `0x01` | ambos | Texto JSON (los mensajes de XiaoZhi, más `abo_hora`, `abo_panel`, `abo_aviso`, `abo_despertar`, `abo_gesto`, `abo_vista`, `abo_espejo`, `abo_atento` y `abo_texto`) |
| `0x02` | ambos | Audio Opus de la conversación (y la alarma de los avisos, con el robot en reposo) |
| `0x03` | robot → PC | Audio de vigilia (sin uso desde que la palabra de activación corre en el chip) |
| `0x10` / `0x11` | robot → PC | Abrir / cerrar la conversación |
| `0x12` / `0x13` | PC → robot | Conversación abierta / cerrada |
| `0x14` | PC → robot | Latido del puente (cada 2 s) |
| `0x20` | robot → PC | Línea de log |

## Hardware

**Spotpear ESP32-S3-LCD-1.28-BOX** (versión delgada, sin táctil): ESP32-S3 con 16 MB de flash y 8 MB de PSRAM,
pantalla redonda GC9A01A de 240 × 240, códec ES8311 con dos micrófonos y parlante, un LED RGB y los botones de
encendido y Boot. Se conecta por el USB-C, que es el USB nativo del chip: Windows lo reconoce sin instalar
controladores.

## Basado en XiaoZhi

Parte de [XiaoZhi ESP32](https://github.com/78/xiaozhi-esp32) **v2.6.0** (licencia MIT, ver `LICENSE`), con
ESP-IDF 6.1. Hasta diciembre de 2026 se basó en la v2.0.3, la que traía el robot de fábrica. Los README originales quedaron en [README_xiaozhi_en.md](README_xiaozhi_en.md),
[README_xiaozhi_zh.md](README_xiaozhi_zh.md) y [README_xiaozhi_ja.md](README_xiaozhi_ja.md).

Todo lo propio está detrás de la opción `CONFIG_ABO_USB_PROTOCOL`, activa solo para esta placa:

| Cambio | Dónde |
|---|---|
| Protocolo por USB, con audio de vigilia | `main/protocols/usb_protocol.*` |
| Sin WiFi ni OTA; hora, vistas, avisos y modo atento/mudo | `main/application.*` |
| Vista a pantalla completa (Hoy, Tareas), tema oscuro, diseño para la pantalla redonda | `main/display/*` |
| Caras de Abo: 21 emociones, 7 gestos quietos, 12 animados (GIF) y 3 estados con micrófono | `main/boards/spotpear/sp-esp32-s3-1.28-box/abo_emojis/` |
| Gesto por unos segundos (`abo_gesto`), que manda sobre las demás caras hasta que vence | `main/application.*` |
| Botón: clic, doble clic y apretado largo; sin táctil ni ahorro de energía | `main/boards/spotpear/sp-esp32-s3-1.28-box/` |
| Espejo: sobre de correo, globito de Teams y anillo de tiempo (`abo_espejo`) | `main/display/lcd_display.*` |
| Luz verde al escuchar, latido verde-morado al hablar, respiro lento si hay algo pendiente | `main/led/single_led.*` |
| Pantalla en español; palabra de activación «Hola ESP» en el chip; micrófono a 36 dB | `config.json`, `main/audio/` |
| Compilación automática solo de esta placa | `.github/workflows/abo-build.yml` |

## Compilar y grabar

Cada push a `main` compila en GitHub Actions (`espressif/idf:release-v6.1`) y publica `merged-binary.bin` como
versión `abo-build-N`, con su huella SHA-256.

Compilar a mano, con ESP-IDF 6.1:

```bash
python scripts/build.py spotpear/sp-esp32-s3-1.28-box --language es-ES --wake-word wn10_es_holaesp
```

`merged-binary.bin` se graba desde `0x0`. En modo de grabación el robot se apaga solo a los pocos segundos, así que
conviene grabar en trozos (de 256 KB, por ejemplo) y verificar cada uno. De una vez, con `esptool`:

```bash
python -m esptool --chip esp32s3 --port COM3 write-flash 0x0 merged-binary.bin
```

Antes de grabar por primera vez, conviene respaldar la memoria completa (16 MB) con `read-flash`.

## Lo que viene

- Que lo que se personaliza de Abo en el computador (color, brillo, voz o pitidos) llegue solo al robot.
- Que hable moviendo la cara.
