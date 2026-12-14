#!/usr/bin/env python3
"""Validate the declarative app packages in apps/<id>/app.json and pack them.

  python3 tools/pack_apps.py --check        validate only (CI host-tests)
  python3 tools/pack_apps.py --out dist     also write apps-index.json and app-<id>.json

Folders starting with "_" (examples) are validated but not shipped. The
checks mirror the firmware (firmware/dialos-s3/main/apps.c and rt.c) so a
package that passes here installs on the Dial.
"""
import argparse
import hashlib
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
WIDGETS = {"text", "status", "toggle", "button", "dial"}
ACCOUNTS = {"ha-araruama", "ha-sp", "ha-sao-paulo"}
ENTITY = re.compile(r"^[a-z0-9_]+\.[a-z0-9_]+$")
SECURE = ("alarm_control_panel.", "lock.")
MAX_ITEMS = 24
MAX_BYTES = 64 * 1024


def entities_of(item):
    out = []
    if "entity" in item:
        out.append(item["entity"])
    b = item.get("bind")
    if isinstance(b, str):
        if not b.startswith("ha:"):
            raise ValueError(f"bind \"{b}\" deve começar com ha:")
        e = b[3:].split(".attr.")[0]
        if e.endswith(".state"):
            e = e[: -len(".state")]
        out.append(e)
    tap = item.get("on_tap") or {}
    if "entity" in tap:
        out.append(tap["entity"])
    return out


def validate(p, raw):
    if len(raw) > MAX_BYTES:
        raise ValueError("maior que 64 KB")
    if p.get("schema") != "dialos.app/0":
        raise ValueError('schema deve ser "dialos.app/0"')
    pid = p.get("id", "")
    if not re.fullmatch(r"[a-z0-9-]{1,31}", pid):
        raise ValueError("id inválido (a-z, 0-9, -; até 31)")
    for k in ("name", "version", "entry"):
        if not isinstance(p.get(k), str) or not p[k]:
            raise ValueError(f"falta {k}")
    if p.get("engine") != "ha":
        raise ValueError('engine deve ser "ha" (v0)')
    if p.get("account") not in ACCOUNTS:
        raise ValueError("account deve ser ha-araruama ou ha-sp")
    perms = p.get("permissions")
    if not isinstance(perms, list):
        raise ValueError("falta permissions")
    screens = p.get("screens")
    if not isinstance(screens, dict) or not screens:
        raise ValueError("falta screens")
    if p["entry"] not in screens:
        raise ValueError("entry não aponta para uma tela")
    for sid, sc in screens.items():
        if sc.get("layout", "list") != "list":
            raise ValueError(f"{sid}: layout {sc.get('layout')} ainda não suportado (v0: list)")
        items = sc.get("items")
        if not isinstance(items, list):
            raise ValueError(f"{sid}: falta items")
        if len(items) > MAX_ITEMS:
            raise ValueError(f"{sid}: no máximo {MAX_ITEMS} itens")
        for i, it in enumerate(items):
            where = f"{sid}[{i}]"
            if it.get("type") not in WIDGETS:
                raise ValueError(f"{where}: widget {it.get('type')} desconhecido")
            tap = it.get("on_tap") or {}
            if "goto" in tap and tap["goto"] not in screens:
                raise ValueError(f"{where}: goto {tap['goto']} não existe")
            for e in entities_of(it):
                if not ENTITY.match(e):
                    raise ValueError(f"{where}: entidade inválida {e}")
                if e.startswith(SECURE):
                    raise ValueError(f"{where}: {e} é ação segura: fica no app Casa (PIN)")
            if it["type"] == "dial" and not (it.get("entity") and it.get("service")):
                raise ValueError(f"{where}: dial precisa de entity e service")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--out")
    a = ap.parse_args()
    if a.out:
        pathlib.Path(a.out).mkdir(parents=True, exist_ok=True)
    index, bad = [], 0
    ids = set()
    for f in sorted((ROOT / "apps").glob("*/app.json")):
        raw = f.read_bytes()
        try:
            p = json.loads(raw)
            validate(p, raw)
            if p["id"] in ids:
                raise ValueError(f"id {p['id']} repetido")
            ids.add(p["id"])
        except (ValueError, json.JSONDecodeError) as e:
            print(f"::error file={f.relative_to(ROOT)}::{e}")
            bad += 1
            continue
        print(f"ok  {f.relative_to(ROOT)}  ({p['id']} {p['version']})")
        if f.parent.name.startswith("_"):
            continue
        name = f"app-{p['id']}.json"
        index.append({"id": p["id"], "version": p["version"], "file": name,
                      "sha256": hashlib.sha256(raw).hexdigest(), "size": len(raw)})
        if a.out:
            out = pathlib.Path(a.out)
            out.mkdir(parents=True, exist_ok=True)
            (out / name).write_bytes(raw)
    if bad:
        sys.exit(1)
    if a.out:
        (pathlib.Path(a.out) / "apps-index.json").write_text(
            json.dumps({"schema": "dialos.apps-index/0", "apps": index}, indent=1) + "\n")
        print(f"apps-index.json: {len(index)} app(s)")


if __name__ == "__main__":
    main()
