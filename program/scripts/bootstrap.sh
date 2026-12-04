#!/bin/sh
# One-time setup: initialise git and add the SDL3 and TinyCC submodules. It never commits.
# Safe to re-run; steps that are already done are skipped.
set -eu
cd "$(dirname "$0")/../.."   # the repository root (Penguin-Explosion)

command -v git >/dev/null || { echo "git not found - install it with your package manager"; exit 1; }

[ -d .git ] || git init -b main

add_sub() { # url path
  if [ -e "$2/.git" ]; then return; fi
  rm -rf ".git/modules/$2" "$2"
  git config -f .gitmodules --remove-section "submodule.$2" 2>/dev/null || true
  git config --remove-section "submodule.$2" 2>/dev/null || true
  git submodule add --force "$1" "$2"
}

[ -f .gitmodules ] && git submodule update --init

# repo.or.cz (TinyCC's main host) refuses UK connections (HTTP 451), so use the GitHub mirror.
add_sub https://github.com/libsdl-org/SDL.git libs/SDL
add_sub https://github.com/TinyCC/tinycc.git   libs/tinycc

git -C libs/SDL fetch --tags --quiet
SDL_TAG=$(git -C libs/SDL tag -l 'release-3.*' --sort=-v:refname | head -n 1)
git -C libs/SDL checkout --quiet "$SDL_TAG"
echo "SDL pinned to $SDL_TAG"
echo "TinyCC pinned to $(git -C libs/tinycc rev-parse --short HEAD)"
echo "Done. Nothing was committed."
