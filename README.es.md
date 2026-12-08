# Clawdpad

**Un control remoto de bolsillo para Claude Code, con tres teclas y una pantalla chica.** Mira qué está haciendo
Claude, aprueba permisos, interrumpe y manda prompts o comandos sin tocar el teclado.

[Read in English](README.md)

![Pantallas](docs/images/screens.png)

> Proyecto personal no oficial. Sin relación ni aval de Anthropic. "Claude", "Claude Code" y la mascota Clawd son
> de Anthropic.

## Qué hace

- Estado de Claude Code en vivo: trabajando, pidiendo permiso, terminado.
- Aprobar, rechazar o "permitir siempre" desde las teclas.
- Menú horizontal con varios niveles, definido en un JSON: prompts, slash commands, skills, teclas y comandos de
  shell con la salida en pantalla.
- Todo por WiFi, nada que emparejar. La placa encuentra el servidor sola.
- Configuración del WiFi desde el teléfono (portal cautivo).
- A batería, con apagado por software.

![Pantallas de configuración](docs/images/screens-setup.png)

## Seguridad

El servidor puede escribir en tu Mac, así que todo pedido que llega por la red se autentica:

- La placa genera una clave al azar de 80 bits. La copias una vez en la Mac; nunca viaja por la red.
- Pedidos y respuestas van firmados con HMAC-SHA256 y no se pueden repetir. Un servidor falso no puede meterle un
  menú a la placa.
- Los hooks de Claude Code solo se aceptan desde la propia Mac.

El tráfico va firmado, **no cifrado**: alguien que espíe tu red podría leer lo que muestra la pantalla (comandos,
nombres de archivos, salida de shell). Los ítems `shell` del menú ejecutan lo que pongas en tu archivo de menú.

## Qué hace falta

| Parte | Notas |
|---|---|
| [Waveshare ESP32-S3-LCD-1.47B](https://www.waveshare.com/wiki/ESP32-S3-LCD-1.47B) | ST7789 172×320, USB-C, carga de LiPo |
| 3 switches mecánicos | tipo MX, con sus teclas |
| Batería LiPo chica | 3,7 V |
| 2 tornillos M2, cable fino | |
| Impresora 3D | archivos en [`hardware/`](hardware) |
| Una Mac | las teclas se inyectan con `osascript`; Linux y Windows todavía no |

## 1. Carcasa

| | |
|---|---|
| ![Carcasa](docs/images/case.png) | ![Vista explotada](docs/images/case-exploded.png) |

Imprime [`clawdpad_body.stl`](hardware/clawdpad_body.stl) y [`clawdpad_lid.stl`](hardware/clawdpad_lid.stl).
El cuerpo se genera a partir de [`key.stl`](hardware/key.stl) con [`build_case.py`](hardware/build_case.py)
(`pip install trimesh shapely manifold3d numpy`).

La carcasa no deja expuestos los botones BOOT/RESET: prueba todo antes de cerrarla.

## 2. Cableado

![Cableado](docs/images/wiring.svg)

Cada switch va entre su GPIO y GND (pull-up interno). La batería a los pads **BAT** y **G**.
Verifica la polaridad con la serigrafía de tu placa antes de conectarla.

## 3. Firmware

Arduino IDE con el paquete de placas **esp32** (probado con 3.3.8) y la librería **Adafruit GFX**.
Abre `firmware/clawdpad/clawdpad.ino` y elige:

- Placa **ESP32S3 Dev Module**, Flash **16MB**, PSRAM **OPI PSRAM**, USB CDC On Boot **Enabled**
- Partition Scheme **Huge APP (3MB No OTA/1MB SPIFFS)**

O con `arduino-cli`:

```bash
arduino-cli compile --upload -p /dev/cu.usbmodemXXXX --fqbn esp32:esp32:esp32s3:PSRAM=opi,CDCOnBoot=cdc,FlashSize=16M,PartitionScheme=huge_app firmware/clawdpad
```

No hace falta configurar nada. Si quieres dejar tu red grabada, copia `secrets.example.h` como `secrets.h`
(git lo ignora).

## 4. WiFi

Sin red guardada (o tras 20 s sin WiFi) la placa crea `Clawdpad-XXXX`; la clave se ve en la pantalla.
Conéctate, abre `http://192.168.4.1`, elige tu red (2,4 GHz) y guarda.

## 5. Servidor

Desde la carpeta de tu proyecto, en la Mac donde corre Claude Code:

```bash
CLAWDPAD_APP="Terminal" python3 /ruta/a/clawdpad/server/clawdpad_server.py
```

La primera vez la placa muestra **Pair this remote** y una clave de 16 caracteres. Agrégala al comando una vez:

```bash
python3 /ruta/a/clawdpad/server/clawdpad_server.py --pair XXXX-XXXX-XXXX-XXXX
```

Queda guardada en `server/key.local` (git lo ignora). Para desemparejar, borra ese archivo.

Solo usa la librería estándar de Python. Pon en `CLAWDPAD_APP` tu terminal (`Terminal`, `iTerm2`, `WezTerm`...)
para que las teclas vayan siempre ahí; sin eso van a la app que esté al frente.

Permisos de macOS para la app desde la que corre el servidor (Ajustes del Sistema → Privacidad y seguridad):
**Accesibilidad** y **Automatización → System Events**.

### Hooks de Claude Code

Combina el bloque `hooks` de [`server/claude-hooks.json`](server/claude-hooks.json) con tu
`~/.claude/settings.json` y abre una sesión nueva de Claude Code.

| Variable | Por defecto | Para qué |
|---|---|---|
| `CLAWDPAD_APP` | app al frente | app que recibe las teclas |
| `CLAWDPAD_PORT` | `8765` | puerto HTTP (cambiar también `SERVER_PORT` y los hooks) |
| `CLAWDPAD_CWD` | carpeta de arranque | carpeta de los comandos hasta que un hook informe otra |
| `CLAWDPAD_MENU` | `menu.local.json` o `menu.json` | archivo del menú |
| `CLAWDPAD_KEY_FILE` | `server/key.local` | dónde se guarda la clave |
| `CLAWDPAD_DRYRUN` | no | muestra las teclas en vez de pulsarlas |
| `CLAWDPAD_DEBUG` | no | muestra cada evento de los hooks |

La búsqueda automática usa el puerto UDP 8766.

## Controles

| Estado | `<` | `ENTER` | `>` |
|---|---|---|---|
| Reposo / terminó | Arriba | Enter | Abajo |
| Trabajando | Esc (interrumpe) | | |
| Pide permiso | No (Esc) | Sí | Siempre (tecla `2`) |
| Menú | Anterior | Elegir | Siguiente |
| Salida de comando | Subir | Cerrar | Bajar |
| Sin conexión / sin emparejar | | Lista de servidores | |

| Gesto | Acción |
|---|---|
| Mantener `ENTER` | Abrir el menú |
| Mantener `<` | Atrás / Esc |
| Los 3 durante 1,5 s | Apagar |
| `ENTER` + `>` durante 5 s | Encender |
| `<` + `>` durante 10 s | Modo boot, para flashear (se sale con el botón RESET) |

Si cambia la IP del servidor, la placa lo vuelve a buscar. Si hay varios, o la búsqueda falla, elige uno o escribe
la IP desde la pantalla "Offline".

## Tu propio menú

Copia `server/menu.json` como `server/menu.local.json` (git lo ignora) y edítalo. Se recarga solo.
Cada ítem tiene `label` y una acción:

| Campo | Acción |
|---|---|
| `"items": [...]` | submenú |
| `"text": "/code-review"` | escribe el texto y pulsa Enter |
| `"key": "esc"` | `enter esc tab shifttab up down left right backspace space 1-9` |
| `"shell": "git status -sb"` | se ejecuta en la Mac y muestra la salida (20 s de límite) |

Los ítems `shell` aceptan un `"cwd"` opcional.

### Estadísticas

**Stats → Session / Today / Week** muestra modelo, tamaño del contexto, prompts, tokens y las herramientas más
usadas. Se calcula con las transcripciones que Claude Code guarda en tu Mac ([`server/stats.py`](server/stats.py)).
No incluye los límites del plan ni el costo.

### Skills

Un ítem con `"skills": true` se completa solo con lo que Claude Code tiene en tu Mac: skills y comandos del proyecto
actual, los personales (`~/.claude`) y los de los plugins activos (agrupados en un submenú por plugin solo si no
entran todos en una lista de 24). Se rearma cada vez que abres el menú, o cuando eliges **Refresh** dentro de Skills.
Los skills integrados no son archivos en disco: agrégalos en `"items"` al lado.

## Créditos

- [Colaboradores](CONTRIBUTORS.md)
- `Display_ST7789.*` y `BAT_Driver.*` están adaptados del código de ejemplo de Waveshare para esta placa.
- [Adafruit GFX Library](https://github.com/adafruit/Adafruit-GFX-Library)

## Licencia

[MIT](LICENSE) para el código y la carcasa originales. El código de terceros conserva sus condiciones.
