<!-- unleashedapi -->
<p align="center">
  <a href="https://unleashedapi.com/?utm_source=github&utm_medium=readme&utm_campaign=stonedmodder&utm_content=ps-game-state-lib">
    <img src="https://raw.githubusercontent.com/StonedModder/unleashedapi/main/assets/banner.png" alt="UnleashedAPI — uncensored OpenAI-compatible AI API. Free to start." width="100%">
  </a><br>
  <a href="https://unleashedapi.com/?utm_source=github&utm_medium=readme&utm_campaign=stonedmodder&utm_content=ps-game-state-lib"><strong>UnleashedAPI</strong></a> — uncensored OpenAI-compatible models. Free to start, no prompt logging.
</p>

# PS Game State Lib

Standalone PS5 game-state detection payload, C library, and desktop GUI.

PS Game State Lib tells you whether a PS5 title is:

- not loaded,
- loaded but not decisively classified,
- active/running in the foreground, or
- suspended/backgrounded while the Home/Shell UI is foreground.


## v0.1 binary

A compiled payload ELF is included in this repo:

```text
dist/ps-game-state-lib-v0.1.elf
```

Verify it:

```bash
sha256sum -c dist/SHA256SUMS.txt
```

## What is included

```text
include/fg_state.h          C API and TCP response structs
src/fg_state.c              State detection library
src/server.c                TCP query server
payload/main.c              Daemon payload entrypoint
tools/fg_state_gui.py       Python CLI + Tk GUI client
Makefile                    PS5 payload SDK build/deploy/release targets
dist/ps-game-state-lib-v0.1.elf  Prebuilt v0.1 payload
```

## Runtime model

1. Deploy `ps-game-state-lib-v0.1.elf` to a PS5 ELF loader.
2. The payload daemonizes on the console.
3. It listens on TCP port `9877`.
4. Host tools query the daemon every 5 seconds.
5. The payload reports title ID, PID, controller focus, game app ID, ShellUI focus scene, lifecycle marker, and classification.

The active-vs-suspended decision uses Shell/LNC lifecycle evidence from `kern.msgbuf`:

- active: `VideoOut: shared (pid=<eboot pid> appId=<game appId>)` plus `SetControllerFocus(<game appId>)`
- suspended/home: `SetControllerFocus(0x00000007)`, Home/Shell scenes, or `suspendApp()` while the game process remains loaded

Loaded process metadata alone is not treated as proof of foreground activity.

## Requirements

### To use the prebuilt ELF

- PS5 with a working ELF loader, commonly listening on port `9021`.
- Network access from your PC to the PS5.
- Python 3.9+ on the PC for the GUI/client.
- Tkinter for GUI mode. CLI JSON mode does not need a display.

### To build from source

- [`ps5-payload-dev/sdk`](https://github.com/ps5-payload-dev/sdk)
- `make`
- a working PS5 payload clang/lld toolchain
- `PS5_PAYLOAD_SDK` pointing at the installed SDK root

## Deploy the v0.1 ELF

Use your preferred ELF loader/deployer. Example with `prospero-deploy` from the PS5 payload SDK:

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
$PS5_PAYLOAD_SDK/bin/prospero-deploy -h <PS5_IP> -p 9021 dist/ps-game-state-lib-v0.1.elf
```

Or build and deploy from source:

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make
make test PS5_HOST=<PS5_IP> PS5_PORT=9021
```

After deployment, the payload listens on:

```text
<PS5_IP>:9877
```

## Run the GUI

The GUI does not hardcode an IP. Enter your PS5 IP/hostname in the window and click **Query Now**. It refreshes every 5 seconds.

```bash
python tools/fg_state_gui.py
```

You can also prefill the host:

```bash
python tools/fg_state_gui.py --host <PS5_IP>
```

Or with an environment variable:

```bash
PS_GAME_STATE_HOST=<PS5_IP> python tools/fg_state_gui.py
```

## CLI JSON mode

```bash
python tools/fg_state_gui.py --host <PS5_IP> --once
```

Example response:

```json
{
  "state": "suspended_or_home",
  "confidence": "high",
  "titleid": "PPSA19244",
  "pid": 98,
  "controller_focus": "0x00000007",
  "game_appid": "0x00002018",
  "focus_to": "Render.NPXS40002 : AppScene",
  "lifecycle": "suspend",
  "reason": "controller focus is Shell/Home 0x00000007 while title PPSA19244 remains loaded"
}
```

## Build

Linux/macOS/MSYS-style shell:

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make clean release
```

This produces:

```text
ps_game_state_lib.elf
libps_game_state.a
dist/ps-game-state-lib-v0.1.elf
dist/SHA256SUMS.txt
```

## C API

Include:

```c
#include "fg_state.h"
```

Query once inside the payload process:

```c
struct fg_state_response state;
if (fg_state_query(&state) == 0) {
    const char *name = fg_state_class_name(state.classification);
}
```

Important enum values:

```c
FG_STATE_CLASS_NOT_LOADED        // no eboot.bin process found
FG_STATE_CLASS_LOADED_UNKNOWN    // title loaded, no decisive focus/lifecycle evidence
FG_STATE_CLASS_ACTIVE_RUNNING    // game appId owns controller focus
FG_STATE_CLASS_SUSPENDED_OR_HOME // game loaded, Shell/Home focus or suspend evidence
```

## TCP protocol

The host sends this packed little-endian packet:

```c
struct fg_state_packet {
    uint32_t magic;   // 0x46534731, "FSG1"
    uint32_t cmd;     // 1 = query
    uint32_t datalen; // 0 for v0.1
};
```

The daemon replies:

1. `uint32_t status` (`0` = OK)
2. packed `struct fg_state_response`

The Python client in `tools/fg_state_gui.py` is the reference host implementation.

## License

MIT for this repository's source. The PS5 payload SDK/toolchain and any loader you use have their own licenses.
