#!/usr/bin/env python3
"""
Resumen de uso de Claude Code para la pantalla del control (28 columnas).
Lee las transcripciones locales de ~/.claude/projects; no envia nada a ningun lado.

    python3 stats.py session     # la sesion actual
    python3 stats.py today       # todo lo de hoy
    python3 stats.py week        # los ultimos 7 dias
"""
import json
import os
import re
import sys
from collections import Counter
from datetime import datetime, timedelta
from pathlib import Path

PROJECTS = Path(os.environ.get("CLAUDE_CONFIG_DIR") or Path.home() / ".claude") / "projects"


def entries(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                try:
                    e = json.loads(line)
                except ValueError:
                    continue
                if isinstance(e, dict):
                    yield e
    except OSError:
        return


def when(e):
    try:
        return datetime.fromisoformat(e["timestamp"].replace("Z", "+00:00")).astimezone()
    except (KeyError, ValueError, AttributeError):
        return None


def is_prompt(e):
    """Un mensaje escrito por la persona (no resultados de herramientas ni avisos internos)."""
    if e.get("type") != "user" or e.get("isMeta") or e.get("isSidechain") or e.get("isCompactSummary"):
        return False
    content = (e.get("message") or {}).get("content")
    if isinstance(content, str):
        text = content
    elif isinstance(content, list) and not any(b.get("type") == "tool_result" for b in content if isinstance(b, dict)):
        text = " ".join(b.get("text", "") for b in content if isinstance(b, dict))
    else:
        return False
    return bool(text.strip()) and not text.lstrip().startswith(("<local-command", "<task-notification", "[Request interrupted"))


def collect(files, since=None):
    usage, tools = {}, {}
    prompts, times, context, model = set(), [], 0, ""
    sessions = set()
    for path in files:
        for e in entries(path):
            t = when(e)
            if since and (not t or t < since):
                continue
            if t:
                times.append(t)
            if is_prompt(e) and path.parent.name != "subagents":
                prompts.add(e.get("uuid") or len(prompts))
                sessions.add(path)
            if e.get("type") != "assistant":
                continue
            msg = e.get("message") or {}
            u, mid = msg.get("usage"), msg.get("id") or e.get("uuid")
            for block in msg.get("content") or []:
                if isinstance(block, dict) and block.get("type") == "tool_use":
                    tools[block.get("id")] = str(block.get("name", "?"))
            if not isinstance(u, dict) or str(msg.get("model", "")).startswith("<"):
                continue
            usage[mid] = (u, str(msg.get("model", "")))   # una respuesta ocupa varias lineas: contarla una vez
            if not e.get("isSidechain") and path.parent.name != "subagents":
                model = str(msg.get("model", ""))
                context = sum(u.get(k) or 0 for k in ("input_tokens", "cache_read_input_tokens", "cache_creation_input_tokens"))
    total, models = Counter(), Counter()
    for u, name in usage.values():
        models[name] += 1
        for k in ("input_tokens", "output_tokens", "cache_read_input_tokens", "cache_creation_input_tokens"):
            total[k] += u.get(k) or 0
    return dict(total=total, tools=Counter(tools.values()), models=models, prompts=len(prompts),
                times=times, context=context, model=model, sessions=len(sessions), replies=len(usage))


def num(n):
    for limit, suffix in ((1e9, "G"), (1e6, "M"), (1e3, "k")):
        if n >= limit:
            return f"{n / limit:.1f}{suffix}"
    return str(int(n))


def short(model):
    return re.sub(r"-\d{8}$", "", model.replace("claude-", "")) or "?"


def row(label, value):
    return f"{label:<10}{value}"[:28]


def tool_rows(tools):
    out = ["", "Top tools"]
    for name, n in tools.most_common(6):
        name = name.split("__")[-1][:20]
        out.append(f" {name:<20}{n:>6}"[:28])
    return out if tools else []


def token_rows(total):
    return [row("Output", num(total["output_tokens"])), row("Input", num(total["input_tokens"])),
            row("Cache rd", num(total["cache_read_input_tokens"])), row("Cache new", num(total["cache_creation_input_tokens"]))]


def current_transcript():
    given = os.environ.get("CLAUDE_TRANSCRIPT")             # la informan los hooks
    if given and os.path.isfile(given):
        return Path(given)
    cwd = os.environ.get("CLAUDE_CWD") or os.getcwd()
    folder = PROJECTS / re.sub(r"[^A-Za-z0-9]", "-", cwd)
    files = list(folder.glob("*.jsonl")) or list(PROJECTS.glob("*/*.jsonl"))
    return max(files, key=lambda p: p.stat().st_mtime) if files else None


def session():
    path = current_transcript()
    if not path:
        return ["No Claude Code sessions", "found on this computer."]
    files = [path] + sorted((path.parent / path.stem).glob("subagents/*.jsonl"))
    s = collect(files)
    cwd = next((e["cwd"] for e in entries(path) if e.get("cwd")), "")
    mins = int((max(s["times"]) - min(s["times"])).total_seconds() // 60) if s["times"] else 0
    age = f"{mins // 1440}d {mins % 1440 // 60}h" if mins >= 1440 else f"{mins // 60}h {mins % 60}m"
    return [os.path.basename(cwd)[:28] or "session",
            row("Model", short(s["model"])),
            row("Context", num(s["context"])),
            row("Prompts", s["prompts"]),
            row("Span", age),
            row("Tools", sum(s["tools"].values()))] + token_rows(s["total"]) + tool_rows(s["tools"])


def period(days, title):
    since = datetime.now().astimezone().replace(hour=0, minute=0, second=0, microsecond=0) - timedelta(days=days - 1)
    files = [p for p in PROJECTS.rglob("*.jsonl") if p.stat().st_mtime >= since.timestamp()]
    s = collect(files, since)
    out = [title,
           row("Prompts", s["prompts"]),
           row("Sessions", s["sessions"]),
           row("Replies", s["replies"]),
           row("Tools", sum(s["tools"].values()))] + token_rows(s["total"])
    if s["models"]:
        out += ["", "Replies by model"] + [f" {short(m)[:20]:<20}{n:>6}"[:28] for m, n in s["models"].most_common(5)]
    return out + tool_rows(s["tools"])


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else "session"
    lines = period(1, "Today") if what == "today" else period(7, "Last 7 days") if what == "week" else session()
    print("\n".join(lines))
