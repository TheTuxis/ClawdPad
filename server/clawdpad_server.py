#!/usr/bin/env python3
"""
Servidor de estado para Clawdpad.

Recibe los eventos (hooks) de Claude Code en  POST /event
y le entrega el estado a la placa ESP32 en     GET  /state
La placa avisa de las teclas que pulsa en      POST /key?k=<tecla>  y  POST /type?enter=0|1 (texto en el cuerpo)

Todo lo que viene de la red va firmado con la clave del control (HMAC-SHA256). La primera vez:
    python3 clawdpad_server.py --pair XXXX-XXXX-XXXX-XXXX     # la clave que muestra la pantalla
/event (los hooks) solo se acepta desde esta misma compu.

Solo usa la libreria estandar de Python 3.
    python3 clawdpad_server.py            # escucha en 0.0.0.0:8765
"""
import hashlib
import hmac
import secrets
import queue
import json
import os
import re
import socket
import socketserver
import subprocess
import sys
import threading
import time
import unicodedata
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HOST = os.environ.get("CLAWDPAD_HOST", "0.0.0.0")
PORT = int(os.environ.get("CLAWDPAD_PORT", "8765"))
DISCOVERY_PORT = 8766           # la placa pregunta "donde estas?" por broadcast UDP
WORKING_TIMEOUT = 15 * 60       # si no llegan eventos en 15 min, volver a "idle"

LOCK = threading.Lock()
S = {
    "state": "idle",          # idle | working | permission | done
    "since": time.time(),     # cuando cambio el estado
    "turn_start": time.time(),
    "turn_end": time.time(),
    "tool": "",
    "detail": "",
    "msg": "",
    "prompt": "",
    "hist": [],               # lineas "Tool(detalle)", la mas reciente primero
    "last_event": time.time(),
    "cwd": os.path.expanduser(os.environ.get("CLAWDPAD_CWD") or os.getcwd()),   # carpeta del proyecto (los hooks la actualizan solos)
}

_HERE = os.path.dirname(os.path.abspath(__file__))
_LOCAL_MENU = os.path.join(_HERE, "menu.local.json")     # tu menu personal (no se sube al repo)
MENU_FILE = os.environ.get("CLAWDPAD_MENU") or (_LOCAL_MENU if os.path.exists(_LOCAL_MENU) else os.path.join(_HERE, "menu.json"))
MAX_NODES = 128                   # el firmware usa el mismo limite
MAX_PER_LEVEL = 24
RUN_TIMEOUT = 20
OUT_COLS = 28                     # columnas que entran en la pantalla
OUT_LINES = 32

MENU = {"ver": "0", "nodes": []}                  # menu aplanado (se rearma cada vez que la placa lo pide)
RUN = {"status": "none", "title": "", "lines": []}  # resultado de la ultima accion: none|run|ok|err


def ascii_line(text, n):
    """La pantalla solo dibuja ASCII: normaliza, quita saltos de linea y recorta."""
    text = unicodedata.normalize("NFKD", str(text)).encode("ascii", "ignore").decode()
    text = " ".join(text.split())
    return text[:n]


def tool_detail(name, inp):
    if not isinstance(inp, dict):
        return ""
    for key in ("command", "file_path", "path", "pattern", "url", "query", "description", "prompt"):
        if inp.get(key):
            val = str(inp[key])
            if key in ("file_path", "path"):
                val = val.replace(os.path.expanduser("~"), "~")
            return val
    return ""


def set_state(new):
    if S["state"] != new:
        S["state"] = new
        S["since"] = time.time()
        if new in ("working", "done"):
            S["msg"] = ""             # el aviso de permiso ya no aplica


def on_event(ev):
    name = ev.get("hook_event_name", "")
    now = time.time()
    with LOCK:
        S["last_event"] = now
        if isinstance(ev.get("cwd"), str) and ev["cwd"]:
            S["cwd"] = ev["cwd"]
        if isinstance(ev.get("transcript_path"), str):
            S["transcript"] = ev["transcript_path"]
        if name == "SessionStart":
            set_state("idle")
            S["hist"] = []
        elif name == "UserPromptSubmit":
            S["prompt"] = ascii_line(ev.get("prompt", ""), 90)
            S["turn_start"] = now
            S["tool"], S["detail"], S["msg"] = "", "", ""
            S["hist"] = []
            set_state("working")
        elif name == "PreToolUse":
            tool = ascii_line(ev.get("tool_name", ""), 22)
            detail = ascii_line(tool_detail(tool, ev.get("tool_input")), 150)
            S["tool"], S["detail"] = tool, detail
            S["hist"].insert(0, ascii_line(f"{tool}({detail})" if detail else tool, 54))
            S["hist"] = S["hist"][:2]
            if S["state"] != "permission":
                set_state("working")
        elif name == "PostToolUse":
            if S["state"] in ("permission", "idle", "done"):
                set_state("working")
        elif name == "Notification":
            msg = ascii_line(ev.get("message", ""), 90)
            ntype = ev.get("notification_type", "")
            if ntype == "permission_prompt" or "permission" in msg.lower():
                S["msg"] = msg
                set_state("permission")
            elif S["state"] != "done":
                S["msg"] = msg
                set_state("idle")
        elif name == "Stop":
            S["turn_end"] = now
            set_state("done")
        elif name == "SessionEnd":
            set_state("idle")


# ───────────────────────── teclas hacia la compu (reemplaza al Bluetooth) ─────────────────────────
# La placa pide por WiFi "pulsa tal tecla" o "escribe este texto" y el servidor lo inyecta con osascript
# en la app que tengas al frente (o en CLAWDPAD_APP, p. ej. "Terminal" / "iTerm2" / "Ghostty").
# macOS pide permiso de Accesibilidad para la app desde la que corre este servidor (la primera vez).
TARGET_APP = os.environ.get("CLAWDPAD_APP", "")
DRYRUN = bool(os.environ.get("CLAWDPAD_DRYRUN"))
KEYCODES = {"enter": 36, "esc": 53, "tab": 48, "up": 126, "down": 125, "left": 123, "right": 124,
            "backspace": 51, "space": 49,
            "1": 18, "2": 19, "3": 20, "4": 21, "5": 23, "6": 22, "7": 26, "8": 28, "9": 25}
KEYQ = queue.Queue(maxsize=64)


def _osa(lines):
    script = ""
    if TARGET_APP:
        script += f'tell application "{TARGET_APP}" to activate\ndelay 0.15\n'
    script += 'tell application "System Events"\n' + "\n".join(lines) + "\nend tell"
    if DRYRUN:
        print("osascript:", script.replace("\n", " ; "), flush=True)
        return
    try:
        subprocess.run(["osascript", "-e", script], timeout=10, stdin=subprocess.DEVNULL,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True)
    except subprocess.CalledProcessError as e:
        print("osascript fallo (¿permiso de Accesibilidad?):", e.stderr.decode(errors="replace").strip(), flush=True)
    except (OSError, subprocess.TimeoutExpired) as e:
        print("osascript:", e, flush=True)


def _inject(kind, arg, enter=False):
    if kind == "k":
        if arg == "shifttab":
            _osa(["key code 48 using {shift down}"])
        elif arg in KEYCODES:
            _osa([f"key code {KEYCODES[arg]}"])
    else:
        text = ascii_line(arg, 200).replace("\\", "\\\\").replace('"', '\\"')
        lines = [f'keystroke "{text}"'] if text else []
        if enter:
            lines.append("delay 0.1" if text else "")
            lines.append("key code 36")
        _osa([l for l in lines if l])


def _key_worker():
    while True:
        kind, arg, enter = KEYQ.get()
        try:
            _inject(kind, arg, enter)
        except Exception as e:                       # noqa: BLE001
            print("inject:", e, flush=True)


def send_key(name):
    try:
        KEYQ.put_nowait(("k", name, False))
    except queue.Full:
        pass


def send_text(text, enter):
    try:
        KEYQ.put_nowait(("t", text, enter))
    except queue.Full:
        pass


def on_key(k):
    """Pulsa la tecla en la compu y cambia el estado de forma optimista."""
    send_key(k)
    with LOCK:
        if k == "esc" and S["state"] in ("working", "permission"):
            S["turn_end"] = time.time()
            set_state("idle")                      # interrumpido (Claude no manda Stop al interrumpir)
        elif k in ("enter", "2") and S["state"] == "permission":
            set_state("working")                   # aprobaste: sigue trabajando


# ───────────────────────── skills instalados en Claude Code ─────────────────────────
# Un item del menu con "skills": true se completa solo con lo que haya en esta compu:
# skills y comandos del proyecto actual, los personales (~/.claude) y los de los plugins activos.
SAFE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:-]{0,60}$")   # es lo que se va a tipear: nada raro


def _read_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def _frontmatter(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            head = f.read(4096)
    except OSError:
        return {}
    if not head.startswith("---"):
        return {}
    block = head[3:].split("\n---", 1)[0]
    return {k: v.strip().strip("'\"") for k, v in re.findall(r"^([A-Za-z-]+):(.*)$", block, re.M)}


def _scan(base):
    """Nombres invocables con /nombre dentro de una carpeta .claude o de un plugin."""
    found = []
    for folder in ("skills", "commands"):
        root = os.path.join(base, folder)
        for dirpath, dirnames, filenames in os.walk(root, followlinks=True):
            depth = os.path.relpath(dirpath, root).count(os.sep) + (dirpath != root)
            if depth >= (1 if folder == "skills" else 3):
                dirnames[:] = []
            for fn in filenames:
                if folder == "skills" and (fn != "SKILL.md" or depth != 1):
                    continue
                if folder == "commands" and not fn.endswith(".md"):
                    continue
                path = os.path.join(dirpath, fn)
                meta = _frontmatter(path)
                if meta.get("user-invocable", "").lower() == "false":
                    continue
                name = os.path.basename(dirpath) if folder == "skills" else fn[:-3]
                if folder == "skills" and SAFE_NAME.match(meta.get("name", "")):
                    name = meta["name"]
                if SAFE_NAME.match(name):
                    found.append(name)
    return sorted(set(found), key=str.lower)


def _project_dirs(cwd):
    """Carpetas .claude desde la actual hasta la raiz del repositorio."""
    home = os.path.expanduser("~")
    d = os.path.abspath(cwd)
    while d != home and d != os.path.dirname(d):
        yield os.path.join(d, ".claude")
        if os.path.exists(os.path.join(d, ".git")):
            break
        d = os.path.dirname(d)


def discover_skills(cwd):
    """Items de menu: primero proyecto y personales, despues un submenu por plugin."""
    home = os.path.join(os.path.expanduser("~"), ".claude")
    projects = list(_project_dirs(cwd))
    names = []
    for base in projects + [home]:
        names += [n for n in _scan(base) if n not in names]
    items = [{"label": n, "text": "/" + n} for n in names]

    enabled = {}
    settings = [os.path.join(home, "settings.json")]
    for base in reversed(projects):
        settings += [os.path.join(base, "settings.json"), os.path.join(base, "settings.local.json")]
    for path in settings:
        value = _read_json(path).get("enabledPlugins")
        if isinstance(value, dict):
            enabled.update(value)
    installed = _read_json(os.path.join(home, "plugins", "installed_plugins.json")).get("plugins", {})
    here = os.path.abspath(cwd) + os.sep
    for key, entries in sorted(installed.items()):
        if not enabled.get(key):
            continue
        plugin = key.split("@")[0]
        for e in entries if isinstance(entries, list) else [entries]:
            owner = e.get("projectPath")
            if owner and not here.startswith(os.path.abspath(owner) + os.sep):
                continue
            sub = [{"label": n, "text": f"/{plugin}:{n}"} for n in _scan(e.get("installPath", ""))
                   if SAFE_NAME.match(plugin) and len(plugin) + len(n) < 68]
            if sub:
                items.append({"label": plugin, "items": sub})
                break
    return items


def _count(items):
    return sum(1 + _count(i["items"]) if isinstance(i.get("items"), list) else 1 for i in items)


def expand_skills(items, cwd, budget):
    """Reemplaza los "skills": true por submenus, sin pasarse del limite de la placa."""
    out = []
    for it in items:
        if it.get("skills"):
            own = [{"label": "Refresh", "refresh": True}] + list(it.get("items") or [])   # volver a buscar desde el control
            budget[0] -= 1
            have = {i.get("text") for i in own}
            skills = discover_skills(cwd)
            flat = [leaf for s in skills for leaf in (s["items"] if "items" in s else [s])]
            if len(own) + len(flat) <= MAX_PER_LEVEL:       # entran todos: una sola lista, sin submenus
                skills = flat
            for found in skills:
                if found.get("text") is not None and found["text"] in have:
                    continue
                if isinstance(found.get("items"), list):
                    found = dict(found, items=found["items"][:max(0, min(MAX_PER_LEVEL, budget[0] - 1))])
                    if not found["items"]:
                        continue
                cost = _count([found])
                if cost > budget[0] or len(own) >= MAX_PER_LEVEL:
                    print("skills: no entran todos en el menu de la placa", flush=True)
                    break
                budget[0] -= cost
                own.append(found)
            it = {"label": it.get("label", "Skills"), "items": own}
        elif isinstance(it.get("items"), list):
            it = dict(it, items=expand_skills(it["items"], cwd, budget))
        out.append(it)
    return out


# ───────────────────────── menu configurable ─────────────────────────
def _flatten(items, parent, nodes):
    count = 0
    for it in items:
        if count >= MAX_PER_LEVEL or len(nodes) >= MAX_NODES:
            break
        label = ascii_line(it.get("label", "?"), 22).replace("|", "/") or "?"
        node = {"id": len(nodes) + 1, "parent": parent, "label": label, "kind": "", "arg": "", "shell": "", "cwd": it.get("cwd", "")}
        if isinstance(it.get("items"), list):
            node["kind"] = "m"
            nodes.append(node)
            _flatten(it["items"], node["id"], nodes)
        elif it.get("refresh"):
            node["kind"] = "u"
            nodes.append(node)
        elif it.get("shell"):
            node["kind"], node["shell"] = "r", str(it["shell"])
            nodes.append(node)
        elif it.get("text") is not None:
            node["kind"], node["arg"] = "t", ascii_line(it["text"], 70)
            nodes.append(node)
        elif it.get("key"):
            node["kind"], node["arg"] = "k", ascii_line(it["key"], 20).lower()
            nodes.append(node)
        else:
            continue
        count += 1


def load_menu():
    """Lee menu.json, completa los skills del proyecto actual y lo aplana en una lista de nodos."""
    with LOCK:
        cwd = S["cwd"]
    nodes = []
    try:
        with open(MENU_FILE, encoding="utf-8") as f:
            data = json.load(f)
        items = data.get("menu", data) if isinstance(data, dict) else data
        items = expand_skills(items, cwd, [max(0, MAX_NODES - _count(items))])
        _flatten(items, 0, nodes)
    except (OSError, ValueError, AttributeError, TypeError, KeyError) as e:
        nodes = [{"id": 1, "parent": 0, "label": "menu.json error", "kind": "t", "arg": "", "shell": "", "cwd": ""}]
        print("menu.json:", e, flush=True)
    ver = hashlib.md5(json.dumps([[n["id"], n["parent"], n["label"], n["kind"], n["arg"], n["shell"]] for n in nodes]).encode()).hexdigest()[:8]
    with LOCK:
        MENU.update(ver=ver, nodes=nodes)


def render_menu():
    load_menu()
    with LOCK:
        out = [f"V {MENU['ver']}"]
        out += [f"N {n['id']}|{n['parent']}|{n['kind'] or 'm'}|{n['label']}|{n['arg']}" for n in MENU["nodes"]]
    return "\n".join(out) + "\n"


def _format_output(text):
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    lines = []
    for raw in text.replace("\r", "").split("\n"):
        raw = unicodedata.normalize("NFKD", raw.expandtabs(4)).encode("ascii", "ignore").decode().rstrip()
        parts = [raw[i:i + OUT_COLS] for i in range(0, len(raw), OUT_COLS)] or [""]
        lines += parts
    while lines and not lines[-1]:
        lines.pop()
    if len(lines) > OUT_LINES:
        lines = lines[:OUT_LINES - 1] + ["..."]
    return lines or ["(no output)"]


def _run_worker(node, cwd):
    try:
        with LOCK:
            transcript = S.get("transcript", "")
        env = dict(os.environ, CLAUDE_CWD=cwd, CLAUDE_TRANSCRIPT=transcript, CLAWDPAD_DIR=_HERE)
        p = subprocess.run(node["shell"], shell=True, cwd=cwd, env=env, timeout=RUN_TIMEOUT,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        status = "ok" if p.returncode == 0 else "err"
        lines = _format_output(p.stdout.decode(errors="replace"))
    except subprocess.TimeoutExpired:
        status, lines = "err", [f"Timeout ({RUN_TIMEOUT}s)"]
    except Exception as e:                           # noqa: BLE001 - mostrarlo en la pantalla
        status, lines = "err", _format_output(str(e))
    with LOCK:
        if RUN["title"] == node["label"]:
            RUN.update(status=status, lines=lines)


def start_run(node_id, ver):
    load_menu()
    with LOCK:
        node = next((n for n in MENU["nodes"] if n["id"] == node_id and n["kind"] == "r"), None)
        stale = ver and ver != MENU["ver"]
        if not node or stale:
            RUN.update(status="err", title="Menu", lines=["Menu changed or item not", "found. Reopen the menu."])
            return
        RUN.update(status="run", title=node["label"], lines=[])
        cwd = os.path.expanduser(node["cwd"] or S["cwd"])
        if not os.path.isdir(cwd):
            cwd = os.path.expanduser("~")
    threading.Thread(target=_run_worker, args=(node, cwd), daemon=True).start()


def render_state():
    now = time.time()
    with LOCK:
        if S["state"] == "working" and now - S["last_event"] > WORKING_TIMEOUT:
            set_state("idle")
        st = S["state"]
        if st == "working":
            elapsed = now - S["turn_start"]
        elif st == "done":
            elapsed = S["turn_end"] - S["turn_start"]
        elif st == "permission":
            elapsed = now - S["since"]
        else:
            elapsed = 0
        lines = [
            f"S {st}",
            f"E {int(elapsed)}",
            f"A {int(now - S['since'])}",
            f"T {S['tool']}",
            f"D {S['detail']}",
            f"M {S['msg']}",
            f"P {S['prompt']}",
        ]
        lines += [f"H {h}" for h in S["hist"][:2]]
        lines += [f"X {RUN['status']}", f"Y {RUN['title']}"]
        lines += [f"O {l}" for l in RUN["lines"]]
        return "\n".join(lines) + "\n"


# ───────────────────────── autenticacion ─────────────────────────
# La clave la genera la placa y se guarda aca una vez (--pair). Nunca viaja por la red: cada pedido lleva
# HMAC(clave, sesion + arranque + contador + pedido) y cada respuesta tambien va firmada.
KEY_FILE = os.environ.get("CLAWDPAD_KEY_FILE") or os.path.join(_HERE, "key.local")
SESSION = secrets.token_hex(8)        # cambia en cada arranque: lo capturado antes deja de servir
SEEN = {}                             # arranque de la placa -> ultimo contador aceptado (anti repeticion)
SEEN_LOCK = threading.Lock()
MAX_BODY = 4096
MAX_EVENT = 4 * 1024 * 1024


def clean_key(text):
    return re.sub(r"[^A-Z0-9]", "", text.upper())


def load_key():
    try:
        with open(KEY_FILE, encoding="ascii") as f:
            return clean_key(f.read()).encode()
    except (OSError, UnicodeError):
        return b""


def save_key(text):
    key = clean_key(text)
    if len(key) != 16:
        sys.exit("La clave tiene 16 letras/numeros, como se ve en la pantalla del control.")
    fd = os.open(KEY_FILE, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(key + "\n")
    print("Clave guardada.", flush=True)


def sign(key, *parts, body=b""):
    msg = "".join(p + "\n" for p in parts).encode() + body
    return hmac.new(key, msg, hashlib.sha256).hexdigest()


def check_auth(header, method, path, body):
    """Devuelve (clave, arranque, contador) si el pedido es autentico y nuevo; si no, None."""
    key = load_key()
    parts = (header or "").split(":")
    if not key or len(parts) != 4:
        return None
    session, boot, seq, mac = parts
    if session != SESSION or not seq.isdigit() or len(boot) > 16:
        return None
    good = sign(key, "req", session, boot, seq, method, path, body=body)
    if not hmac.compare_digest(good.encode(), mac.encode("utf-8", "replace")):
        return None
    with SEEN_LOCK:
        if int(seq) <= SEEN.get(boot, 0):
            return None
        SEEN[boot] = int(seq)
    return key, boot, seq


def _discovery_worker():
    """Contesta a la placa para que encuentre este servidor aunque cambie la IP."""
    name = ascii_line(socket.gethostname().split(".")[0], 22) or "server"
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((HOST, DISCOVERY_PORT))
    except OSError as e:
        print("busqueda automatica desactivada:", e, flush=True)
        return
    while True:
        try:
            data, addr = sock.recvfrom(64)
            if data.startswith(b"CLAWDPAD?"):
                sock.sendto(f"CLAWDPAD {PORT} {name}".encode(), addr)
        except OSError as e:
            print("discovery:", e, flush=True)
            time.sleep(1)


def local_ip():
    """IP de esta compu en la red local (no envia ningun paquete)."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("10.255.255.255", 1))
            return s.getsockname()[0]
    except OSError:
        return "?"


class Handler(BaseHTTPRequestHandler):
    timeout = 10                                    # no dejar conexiones colgadas

    def _send(self, code=200, body=b"", auth=None):
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        if auth:
            key, boot, seq = auth
            self.send_header("X-Clawd-Sig", sign(key, "res", SESSION, boot, seq, body=body))
        self.end_headers()
        self.wfile.write(body)

    def _auth(self, body=b""):
        auth = check_auth(self.headers.get("X-Clawd"), self.command, self.path, body)
        if not auth:
            self._send(401, f"S {SESSION}\n".encode())     # la sesion no es secreta
        return auth

    def do_GET(self):
        url = urlparse(self.path)
        if url.path == "/health":
            return self._send(200, b"ok\n")
        if url.path not in ("/state", "/menu"):
            return self._send(404, b"not found\n")
        auth = self._auth()
        if auth:
            render = render_state if url.path == "/state" else render_menu
            self._send(200, render().encode(), auth)

    def do_POST(self):
        url = urlparse(self.path)
        is_event = url.path == "/event"
        # los hooks corren en esta compu: nada desde la red, ni desde una pagina web (Origin)
        if is_event and (self.client_address[0] not in ("127.0.0.1", "::1") or self.headers.get("Origin")):
            return self._send(403, b"forbidden\n")
        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            length = -1
        if not 0 <= length <= (MAX_EVENT if is_event else MAX_BODY):
            return self._send(413, b"bad length\n")
        raw = self.rfile.read(length) if length else b""
        if is_event:
            try:
                on_event(json.loads(raw or b"{}"))
                if os.environ.get("CLAWDPAD_DEBUG"):
                    print("event:", raw.decode(errors="replace")[:300], flush=True)
            except (ValueError, TypeError, AttributeError):
                return self._send(400, b"bad json\n")
            return self._send(200, b"ok\n")
        if url.path not in ("/run", "/type", "/key"):
            return self._send(404, b"not found\n")
        auth = self._auth(raw)
        if not auth:
            return
        q = parse_qs(url.query)
        if url.path == "/run":
            try:
                nid = int((q.get("id") or ["0"])[0])
            except ValueError:
                nid = 0
            start_run(nid, (q.get("v") or [""])[0])
        elif url.path == "/type":
            send_text(raw.decode(errors="replace"), (q.get("enter") or ["0"])[0] == "1")
        else:
            on_key((q.get("k") or [""])[0])
        self._send(200, b"ok\n", auth)

    def log_message(self, *args):                   # silencio: la placa consulta varias veces por segundo
        pass


class Server(ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer.server_bind hace un getfqdn() (DNS inverso) que puede colgarse varios segundos
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = HOST, PORT


def main():
    if "--pair" in sys.argv:
        i = sys.argv.index("--pair")
        save_key(" ".join(sys.argv[i + 1:]))
    threading.Thread(target=_key_worker, daemon=True).start()
    try:
        srv = Server((HOST, PORT), Handler)
    except OSError as e:
        sys.exit(f"No se pudo abrir el puerto {PORT} (¿ya hay un servidor corriendo?): {e}")
    if not load_key():
        print("Sin emparejar: corre este programa con  --pair <clave que muestra la pantalla del control>", flush=True)
    threading.Thread(target=_discovery_worker, daemon=True).start()
    print(f"Clawdpad server en http://{HOST}:{PORT}  (Ctrl+C para salir)", flush=True)
    print(f"IP en la red: {local_ip()}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        sys.exit(0)


if __name__ == "__main__":
    main()
