#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
command -v conan >/dev/null || { printf 'Установите Conan 2: python3 -m pip install --user conan\n' >&2; exit 1; }
command -v cmake >/dev/null || { printf 'Нужен CMake >= 3.25\n' >&2; exit 1; }
build_dir="${TRASSA_BUILD_DIR:-build}"
build_jobs="${TRASSA_BUILD_JOBS:-3}"
mkdir -p "$build_dir"
build_dir="$(cd "$build_dir" && pwd)"
conan profile detect --exist-ok
conan install . --output-folder="$build_dir/conan" --build=missing \
    -s build_type=Release -s compiler.cppstd=20 \
    -c "tools.build:jobs=$build_jobs" -c tools.cmake.cmaketoolchain:user_presets=
cmake --fresh -S . -B "$build_dir" -DCMAKE_TOOLCHAIN_FILE="$build_dir/conan/conan_toolchain.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build_dir" -j "$build_jobs"
ctest --test-dir "$build_dir" --output-on-failure
