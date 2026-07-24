# Changelog

## Unreleased

- Fix titles always classifying as `loaded_unknown` on retail firmware. The
  SceShellCore/LNC lifecycle prints (`SetControllerFocus`, `VideoOut: shared`,
  `OnFocusActiveSceneChanged`, ...) that the classifier scanned for are not
  emitted to `kern.msgbuf` on retail fw, so no decisive branch was ever reached
  even while a game ran in the foreground.
- Add a firmware-independent active/suspended signal based on the eboot
  process's accumulated CPU time (`kinfo_proc.ki_runtime`): the payload samples
  it across a short window and classifies `active_running` vs
  `suspended_or_home` from the delta (and `SSTOP` proc state). The existing
  msgbuf evidence is kept as a higher-confidence override when present.
- Report the human-readable game name. The payload reads the console's
  `sce_sys/param.json` (`localizedParameters.<lang>.titleName`, preferring the
  app's default language, then `en-US`) and exposes it in a new `titlename`
  response field, so clients no longer need an external title-ID lookup.
- Bump the response `version` to `2`. The response struct gained a trailing
  `char titlename[128]`; existing fields keep their offsets. Clients must use
  the updated layout (see `tools/fg_state_gui.py`).

## v0.1

Initial release.

- Standalone PS5 payload daemon exposing game foreground state on TCP port `9877`.
- Static C library interface via `include/fg_state.h`.
- Python CLI and Tk GUI client.
- GUI lets users enter or change their PS5 IP/hostname and payload port.
- Detects loaded game, active/running game, and suspended/home background state by reading the console `kern.msgbuf` lifecycle/focus log from the payload itself.
- Includes prebuilt `dist/ps-game-state-lib-v0.1.elf`.
