#!/usr/bin/env bash
set -euo pipefail

REPO_NAME="${REPO_NAME:-ps-game-state-lib}"
VISIBILITY="${VISIBILITY:-private}" # private or public
DESCRIPTION="PS Game State Lib: standalone PS5 game foreground/suspend state payload, C library, and GUI"

if ! command -v gh >/dev/null 2>&1; then
  echo "gh CLI is required: https://cli.github.com/" >&2
  exit 1
fi

if ! gh auth status >/dev/null 2>&1; then
  echo "GitHub CLI is not authenticated. Run: gh auth login" >&2
  exit 1
fi

case "$VISIBILITY" in
  private) vis_flag="--private" ;;
  public) vis_flag="--public" ;;
  *) echo "VISIBILITY must be private or public" >&2; exit 1 ;;
esac

if ! git remote get-url origin >/dev/null 2>&1; then
  gh repo create "$REPO_NAME" "$vis_flag" --source . --push --description "$DESCRIPTION"
else
  git push -u origin main
fi

git push origin v0.1
if gh release view v0.1 >/dev/null 2>&1; then
  gh release upload v0.1 dist/ps-game-state-lib-v0.1.elf dist/SHA256SUMS.txt --clobber
else
  gh release create v0.1 dist/ps-game-state-lib-v0.1.elf dist/SHA256SUMS.txt \
    --title "PS Game State Lib v0.1" \
    --notes-file CHANGELOG.md
fi
