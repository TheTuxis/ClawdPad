# Clawdpad

**A pocket remote for Claude Code with three keys and a tiny screen.** See what Claude is doing, approve permissions,
interrupt, and send prompts or commands without touching your keyboard.

[Leer en español](README.es.md)

![Screens](docs/images/screens.png)

> Unofficial hobby project. Not affiliated with or endorsed by Anthropic. "Claude", "Claude Code" and the Clawd
> mascot belong to Anthropic.

## Features

- Live state of Claude Code: working, asking for permission, done.
- Approve, reject or "always allow" from the keys.
- Horizontal multi-level menu, configured in a JSON file: prompts, slash commands, skills, keys and shell commands
  whose output shows on the screen.
- WiFi only, nothing to pair. The board finds the server by itself.
- First-time WiFi setup from your phone (captive portal).
- Battery powered, with software power off.

![Setup screens](docs/images/screens-setup.png)

## Security

The server can type into your Mac, so every request from the network is authenticated:

- The board generates a random 80-bit key. You copy it to the Mac once; it never travels over the network.
- Requests and responses are signed with HMAC-SHA256 and cannot be replayed. A fake server cannot feed the board
  a menu.
- Claude Code hooks are only accepted from the Mac itself.

Traffic is signed, **not encrypted**: someone sniffing your network could read what is shown on the screen (commands,
file names, shell output). Menu `shell` items run whatever you put in your menu file.

## Requirements

| Part | Notes |
|---|---|
| [Waveshare ESP32-S3-LCD-1.47B](https://www.waveshare.com/wiki/ESP32-S3-LCD-1.47B) | 172×320 ST7789, USB-C, LiPo charger |
| 3 mechanical switches | MX style, with keycaps |
| Small LiPo battery | 3.7 V |
| 2 M2 screws, thin wire | |
| 3D printer | files in [`hardware/`](hardware) |
| A Mac | key injection uses `osascript`; Linux/Windows are not supported yet |

## 1. Case

| | |
|---|---|
| ![Case](docs/images/case.png) | ![Exploded view](docs/images/case-exploded.png) |

Print [`clawdpad_body.stl`](hardware/clawdpad_body.stl) and [`clawdpad_lid.stl`](hardware/clawdpad_lid.stl).
The body is generated from [`key.stl`](hardware/key.stl) by [`build_case.py`](hardware/build_case.py)
(`pip install trimesh shapely manifold3d numpy`).

The case does not leave the BOOT/RESET buttons exposed: test everything before closing it.

## 2. Wiring

![Wiring](docs/images/wiring.svg)

Each switch goes between its GPIO and GND (internal pull-ups). Battery to the **BAT** and **G** pads.
Check the polarity against the silkscreen of your board before connecting it.

## 3. Firmware

Arduino IDE with the **esp32** board package (tested with 3.3.8) and the **Adafruit GFX Library**.
Open `firmware/clawdpad/clawdpad.ino` and select:

- Board **ESP32S3 Dev Module**, Flash **16MB**, PSRAM **OPI PSRAM**, USB CDC On Boot **Enabled**
- Partition Scheme **Huge APP (3MB No OTA/1MB SPIFFS)**

Or with `arduino-cli`:

```bash
arduino-cli compile --upload -p /dev/cu.usbmodemXXXX --fqbn esp32:esp32:esp32s3:PSRAM=opi,CDCOnBoot=cdc,FlashSize=16M,PartitionScheme=huge_app firmware/clawdpad
```

No configuration needed. Optionally copy `secrets.example.h` to `secrets.h` (ignored by git) to bake in your network.

## 4. WiFi

Without a saved network (or after 20 s without WiFi) the board creates `Clawdpad-XXXX`; the key is on the screen.
Join it, open `http://192.168.4.1`, pick your network (2.4 GHz) and save.

## 5. Server

From your project folder, on the Mac where Claude Code runs:

```bash
CLAWDPAD_APP="Terminal" python3 /path/to/clawdpad/server/clawdpad_server.py
```

The first time, the board shows **Pair this remote** and a 16-character key. Add it to the command once:

```bash
python3 /path/to/clawdpad/server/clawdpad_server.py --pair XXXX-XXXX-XXXX-XXXX
```

It is saved in `server/key.local` (ignored by git). To unpair, delete that file.

Only the Python standard library is needed. Set `CLAWDPAD_APP` to your terminal (`Terminal`, `iTerm2`, `WezTerm`...)
so keys always go there; without it they go to the app in front.

macOS permissions for the app running the server (System Settings → Privacy & Security):
**Accessibility**, and **Automation → System Events**.

### Claude Code hooks

Merge the `hooks` block of [`server/claude-hooks.json`](server/claude-hooks.json) into `~/.claude/settings.json`
and start a new Claude Code session.

| Variable | Default | Purpose |
|---|---|---|
| `CLAWDPAD_APP` | app in front | app that receives the keys |
| `CLAWDPAD_PORT` | `8765` | HTTP port (also change `SERVER_PORT` and the hooks) |
| `CLAWDPAD_CWD` | launch folder | folder for shell commands until a hook reports one |
| `CLAWDPAD_MENU` | `menu.local.json` or `menu.json` | menu file |
| `CLAWDPAD_KEY_FILE` | `server/key.local` | where the key is stored |
| `CLAWDPAD_DRYRUN` | off | print keys instead of pressing them |
| `CLAWDPAD_DEBUG` | off | print every hook event |

Discovery uses UDP port 8766.

## Controls

| State | `<` | `ENTER` | `>` |
|---|---|---|---|
| Idle / done | Up | Enter | Down |
| Working | Esc (interrupt) | | |
| Permission | No (Esc) | Yes | Always (key `2`) |
| Menu | Previous | Select | Next |
| Command output | Scroll up | Close | Scroll down |
| Offline / not paired | | Server list | |

| Gesture | Action |
|---|---|
| Hold `ENTER` | Open the menu |
| Hold `<` | Back / Esc |
| Hold all 3 for 1.5 s | Power off |
| Hold `ENTER` + `>` for 5 s | Power on |
| Hold `<` + `>` for 10 s | Boot mode, for flashing (leave it with the RESET button) |

If the server's IP changes the board looks for it again. With several servers, or if discovery fails, choose one or
type the IP from the Offline screen.

## Your own menu

Copy `server/menu.json` to `server/menu.local.json` (ignored by git) and edit it. It reloads by itself.
Each item has a `label` and one action:

| Field | Action |
|---|---|
| `"items": [...]` | submenu |
| `"text": "/code-review"` | types the text and presses Enter |
| `"key": "esc"` | `enter esc tab shifttab up down left right backspace space 1-9` |
| `"shell": "git status -sb"` | runs on the Mac and shows the output (20 s limit) |

`shell` items accept an optional `"cwd"`.

### Stats

**Stats → Session / Today / Week** shows model, context size, prompts, tokens and the most used tools. It is
computed from the transcripts Claude Code keeps on your Mac ([`server/stats.py`](server/stats.py)). Plan usage
limits and cost are not included.

### Skills

An item with `"skills": true` fills itself with what Claude Code has on your Mac: skills and commands of the
current project, your personal ones (`~/.claude`) and those of enabled plugins (grouped in one submenu per
plugin only if they do not all fit in one list of 24). It is rebuilt every time you
open the menu, or on demand with the **Refresh** entry inside Skills. Built-in skills are not files on disk: list them in `"items"` next to it.

## Credits

- [Contributors](CONTRIBUTORS.md)
- `Display_ST7789.*` and `BAT_Driver.*` are adapted from Waveshare's example code for this board.
- [Adafruit GFX Library](https://github.com/adafruit/Adafruit-GFX-Library)

Code comments are in Spanish.

## License

[MIT](LICENSE) for the original code and case. Third-party code keeps its own terms.
