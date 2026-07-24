#!/usr/bin/env python3
"""GUI and CLI client for PS Game State Lib.

Talks only to the standalone payload TCP server on port 9877. It does not use
Elf-Arsenal, AirPSX, MemDBG, or any host-side PS5 service.
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import struct
import sys
import time
from dataclasses import asdict, dataclass

MAGIC = 0x46534731
CMD_QUERY = 1
DEFAULT_PORT = 9877
REFRESH_MS = 5000

STATE_NAMES = {
    0: "unknown",
    1: "not_loaded",
    2: "loaded_unknown",
    3: "active_running",
    4: "suspended_or_home",
}
CONF_NAMES = {0: "low", 1: "medium", 2: "high"}

# Must match include/fg_state.h struct fg_state_response.
FMT = "<IIIIiQIIIIiIII16s64s32s96s32s160s256s128s"
SIZE = struct.calcsize(FMT)


@dataclass
class State:
    version: int
    classification: int
    state: str
    confidence: str
    pid: int
    proc_state: int
    runtime_us: int
    pctcpu: int
    slptime: int
    game_appid: str
    controller_focus: str
    msgbuf_rc: int
    msgbuf_size: int
    msgbuf_scanned: int
    fw_version: str
    titleid: str
    contentid: str
    comm: str
    focus_to: str
    lifecycle: str
    reason: str
    last_line: str
    titlename: str
    t: float


def _cstr(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


def query(host: str, port: int = DEFAULT_PORT, timeout: float = 4.0) -> State:
    host = host.strip()
    if not host:
        raise ValueError("enter a PS5 IP address or hostname")

    with socket.create_connection((host, port), timeout=timeout) as s:
        s.sendall(struct.pack("<III", MAGIC, CMD_QUERY, 0))
        status_raw = s.recv(4)
        if len(status_raw) != 4:
            raise OSError("short status")
        status = struct.unpack("<I", status_raw)[0]
        if status != 0:
            raise RuntimeError(f"payload returned status 0x{status:08x}")
        data = b""
        while len(data) < SIZE:
            chunk = s.recv(SIZE - len(data))
            if not chunk:
                raise OSError(f"short response {len(data)}/{SIZE}")
            data += chunk

    (
        version, classification, confidence, pid, proc_state, runtime_us,
        pctcpu, slptime, game_appid, controller_focus, msgbuf_rc, msgbuf_size,
        msgbuf_scanned, fw_version, titleid, contentid, comm, focus_to,
        lifecycle, reason, last_line, titlename,
    ) = struct.unpack(FMT, data)

    return State(
        version=version,
        classification=classification,
        state=STATE_NAMES.get(classification, f"state_{classification}"),
        confidence=CONF_NAMES.get(confidence, str(confidence)),
        pid=pid,
        proc_state=proc_state,
        runtime_us=runtime_us,
        pctcpu=pctcpu,
        slptime=slptime,
        game_appid=f"0x{game_appid:08x}" if game_appid else "",
        controller_focus=f"0x{controller_focus:08x}" if controller_focus else "",
        msgbuf_rc=msgbuf_rc,
        msgbuf_size=msgbuf_size,
        msgbuf_scanned=msgbuf_scanned,
        fw_version=f"0x{fw_version:08x}",
        titleid=_cstr(titleid),
        contentid=_cstr(contentid),
        comm=_cstr(comm),
        focus_to=_cstr(focus_to),
        lifecycle=_cstr(lifecycle),
        reason=_cstr(reason),
        last_line=_cstr(last_line),
        titlename=_cstr(titlename),
        t=time.time(),
    )


def run_once(args: argparse.Namespace) -> int:
    st = query(args.host, args.port, args.timeout)
    print(json.dumps(asdict(st), indent=2, sort_keys=True))
    return 0


def run_gui(args: argparse.Namespace) -> int:
    import tkinter as tk
    from tkinter import ttk

    root = tk.Tk()
    root.title("PS Game State Lib")
    root.geometry("940x610")

    style = ttk.Style(root)
    try:
        style.theme_use("clam")
    except tk.TclError:
        pass

    top = ttk.Frame(root, padding=12)
    top.pack(fill="both", expand=True)

    host_var = tk.StringVar(value=args.host.strip())
    port_var = tk.StringVar(value=str(args.port))
    title_var = tk.StringVar(value="PS Game State Lib")
    status = tk.StringVar(value="Enter your PS5 IP/hostname, deploy the ELF, then click Query Now.")

    ttk.Label(top, textvariable=title_var, font=("Segoe UI", 14, "bold")).grid(
        row=0, column=0, columnspan=4, sticky="w", pady=(0, 12)
    )

    ttk.Label(top, text="PS5 IP / host").grid(row=1, column=0, sticky="w", padx=(0, 8))
    host_entry = ttk.Entry(top, textvariable=host_var, width=28)
    host_entry.grid(row=1, column=1, sticky="ew", padx=(0, 12))
    ttk.Label(top, text="payload port").grid(row=1, column=2, sticky="w", padx=(0, 8))
    ttk.Entry(top, textvariable=port_var, width=8).grid(row=1, column=3, sticky="w")

    vars_: dict[str, tk.StringVar] = {}
    fields = [
        "state", "confidence", "titlename", "titleid", "pid", "comm",
        "controller_focus", "game_appid", "focus_to", "lifecycle", "proc_state",
        "runtime_us", "msgbuf_rc", "msgbuf_size", "fw_version", "reason",
        "last_line",
    ]

    body = ttk.Frame(top)
    body.grid(row=3, column=0, columnspan=4, sticky="nsew", pady=(14, 0))
    top.columnconfigure(1, weight=1)
    top.rowconfigure(3, weight=1)
    body.columnconfigure(1, weight=1)

    for i, field in enumerate(fields):
        ttk.Label(body, text=field).grid(row=i, column=0, sticky="nw", padx=(0, 8), pady=3)
        v = tk.StringVar(value="")
        vars_[field] = v
        wrap = 720 if field in {"reason", "last_line"} else 0
        ttk.Label(body, textvariable=v, wraplength=wrap).grid(row=i, column=1, sticky="w", pady=3)

    def current_port() -> int:
        try:
            return int(port_var.get().strip())
        except ValueError as exc:
            raise ValueError("payload port must be a number") from exc

    def refresh(schedule_next: bool = True) -> None:
        host = host_var.get().strip()
        try:
            port = current_port()
            title_var.set(f"PS Game State Lib — {host}:{port}" if host else "PS Game State Lib")
            if not host:
                status.set("Enter your PS5 IP/hostname to start querying.")
            else:
                st = query(host, port, args.timeout)
                data = asdict(st)
                for field in fields:
                    vars_[field].set(str(data.get(field, "")))
                status.set(time.strftime("last update %H:%M:%S; refreshes every 5s"))
        except Exception as exc:  # GUI diagnostic
            status.set(f"ERROR {type(exc).__name__}: {exc}")
        if schedule_next:
            root.after(REFRESH_MS, refresh)

    ttk.Button(top, text="Query Now", command=lambda: refresh(False)).grid(
        row=2, column=1, sticky="w", pady=(10, 0)
    )
    ttk.Label(top, textvariable=status).grid(
        row=4, column=0, columnspan=4, sticky="w", pady=(14, 0)
    )

    host_entry.focus_set()
    refresh(True)
    root.mainloop()
    return 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="Client for PS Game State Lib payload")
    p.add_argument(
        "--host",
        default=os.environ.get("PS_GAME_STATE_HOST", ""),
        help="PS5 IP/hostname. May also be set with PS_GAME_STATE_HOST.",
    )
    p.add_argument("--port", type=int, default=DEFAULT_PORT, help="payload TCP port")
    p.add_argument("--timeout", type=float, default=4.0)
    p.add_argument("--once", action="store_true", help="print one JSON sample and exit")
    args = p.parse_args(argv)
    if args.once and not args.host.strip():
        p.error("--host is required for --once, or set PS_GAME_STATE_HOST")
    if args.once:
        return run_once(args)
    return run_gui(args)


if __name__ == "__main__":
    raise SystemExit(main())
