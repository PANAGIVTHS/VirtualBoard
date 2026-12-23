#!/usr/bin/env bash
# Build vboard and install it as a command (default: ~/.local/bin/vboard).
#   ./install.sh            install to ~/.local
#   ./install.sh /usr/local install elsewhere (may need sudo)
set -euo pipefail
PREFIX=${1:-$HOME/.local}
cd "$(dirname "$0")"

missing=()
command -v verilator >/dev/null || missing+=("verilator (>= 5.0)")
command -v cmake >/dev/null || missing+=("cmake")
command -v c++ >/dev/null || command -v g++ >/dev/null || command -v clang++ >/dev/null || missing+=("a C++ compiler")
if [ ${#missing[@]} -gt 0 ]; then
    echo "vboard needs: ${missing[*]}"
    echo "  Debian/Ubuntu/WSL: sudo apt install verilator cmake g++ libsdl2-dev"
    echo "  macOS:             brew install verilator cmake sdl2"
    exit 1
fi

cmake -S . -B build-install -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" -DVBOARD_BUILD_TESTS=OFF \
    || { echo; echo "CMake failed. Is SDL2 installed? (apt install libsdl2-dev / brew install sdl2)"; exit 1; }
cmake --build build-install -j
cmake --install build-install

echo
echo "Installed: $PREFIX/bin/vboard"
case ":$PATH:" in
    *":$PREFIX/bin:"*) ;;
    *) echo "Add it to your PATH:  echo 'export PATH=\"$PREFIX/bin:\$PATH\"' >> ~/.bashrc && source ~/.bashrc" ;;
esac
echo "Try it:  cd <your project> && vboard run"
