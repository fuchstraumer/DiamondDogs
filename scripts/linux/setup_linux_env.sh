#!/usr/bin/env bash
set -euo pipefail

# Idempotent setup script for building DiamondDogs and Lodestone on Ubuntu 24.04 x86_64.
# Installs system Vulkan/X11/Wayland dev libraries, CMake 4.x and Python build deps,
# and a conda-forge GCC 15 toolchain wrapped with --sysroot=/ and runtime rpaths.

TOOLCHAIN_ROOT="${DD_LINUX_TOOLCHAIN_ROOT:-${HOME}/.local/share/dd-linux-toolchain}"
ENV_DIR="${TOOLCHAIN_ROOT}/env"
WRAPPER_BIN="${TOOLCHAIN_ROOT}/bin"
LOCAL_BIN="${HOME}/.local/bin"
MICROMAMBA_BIN="${LOCAL_BIN}/micromamba"

mkdir -p "${LOCAL_BIN}" "${WRAPPER_BIN}"

echo "[1/4] Installing apt packages..."
sudo apt-get update
sudo apt-get install -y \
    libvulkan-dev \
    mesa-vulkan-drivers \
    vulkan-validationlayers \
    libx11-dev \
    libxrandr-dev \
    libxinerama-dev \
    libxcursor-dev \
    libxi-dev \
    libxkbcommon-dev \
    libwayland-dev \
    wayland-protocols \
    pkg-config \
    ninja-build \
    bzip2 \
    curl \
    ca-certificates \
    ffmpeg \
    clang-tidy \
    clang-format

echo "[2/4] Installing Python build tools (CMake 4.x, lark, numpy, pyyaml, pillow)..."
if command -v python3 >/dev/null 2>&1; then
    PYTHON_BIN="$(command -v python3)"
else
    echo "python3 not found on PATH" >&2
    exit 1
fi

"${PYTHON_BIN}" -m pip install --upgrade "cmake>=4,<5" lark numpy pyyaml pillow

if command -v pyenv >/dev/null 2>&1; then
    pyenv rehash || true
fi

# Ensure cmake 4.x is reachable via ~/.local/bin/cmake if pip installed it outside PATH
PIP_CMAKE="$("${PYTHON_BIN}" - <<'PY'
import shutil, sysconfig, pathlib
found = shutil.which("cmake")
if found and found.startswith("/opt/pyenv"):
    print(found)
else:
    scripts_dir = pathlib.Path(sysconfig.get_path("scripts"))
    cand = scripts_dir / "cmake"
    if cand.exists():
        print(cand)
    else:
        user_cand = pathlib.Path.home() / ".local" / "bin" / "cmake"
        if user_cand.exists():
            print(user_cand)
PY
)"

if [[ -n "${PIP_CMAKE}" && -x "${PIP_CMAKE}" && "${PIP_CMAKE}" != "${LOCAL_BIN}/cmake" ]]; then
    if [[ ! -e "${LOCAL_BIN}/cmake" || -L "${LOCAL_BIN}/cmake" ]]; then
        ln -sf "${PIP_CMAKE}" "${LOCAL_BIN}/cmake"
    fi
fi

echo "[3/4] Installing micromamba and conda-forge GCC 15..."
if [[ ! -x "${MICROMAMBA_BIN}" ]]; then
    curl -Ls https://micro.mamba.pm/api/micromamba/linux-64/latest \
        | tar -xvj -C "${LOCAL_BIN}" --strip-components=1 bin/micromamba
fi

if [[ ! -x "${ENV_DIR}/bin/x86_64-conda-linux-gnu-g++" ]]; then
    "${MICROMAMBA_BIN}" create -y -p "${ENV_DIR}" -c conda-forge \
        "gxx_linux-64=15" \
        "gcc_linux-64=15" \
        "binutils_linux-64"
fi

echo "[4/4] Installing GCC 15 wrappers and LTO tool symlinks..."
cat > "${WRAPPER_BIN}/x86_64-conda-linux-gnu-gcc" <<EOF
#!/usr/bin/env bash
set -euo pipefail
REAL_CC="${ENV_DIR}/bin/x86_64-conda-linux-gnu-gcc"
RPATH_FLAGS=("-Wl,-rpath,${ENV_DIR}/x86_64-conda-linux-gnu/lib64" "-Wl,-rpath,${ENV_DIR}/lib")
should_link=1
for arg in "\$@"; do
    case "\${arg}" in
        -c|-E|-S|-M|-MM|-fsyntax-only|--version|-v|-dumpversion|-dumpmachine|-print-*)
            should_link=0
            break
            ;;
    esac
done
if [[ "\${should_link}" -eq 1 ]]; then
    exec "\${REAL_CC}" --sysroot=/ "\$@" "\${RPATH_FLAGS[@]}"
else
    exec "\${REAL_CC}" --sysroot=/ "\$@"
fi
EOF
chmod +x "${WRAPPER_BIN}/x86_64-conda-linux-gnu-gcc"

cat > "${WRAPPER_BIN}/x86_64-conda-linux-gnu-g++" <<EOF
#!/usr/bin/env bash
set -euo pipefail
REAL_CXX="${ENV_DIR}/bin/x86_64-conda-linux-gnu-g++"
RPATH_FLAGS=("-Wl,-rpath,${ENV_DIR}/x86_64-conda-linux-gnu/lib64" "-Wl,-rpath,${ENV_DIR}/lib")
should_link=1
for arg in "\$@"; do
    case "\${arg}" in
        -c|-E|-S|-M|-MM|-fsyntax-only|--version|-v|-dumpversion|-dumpmachine|-print-*)
            should_link=0
            break
            ;;
    esac
done
if [[ "\${should_link}" -eq 1 ]]; then
    exec "\${REAL_CXX}" --sysroot=/ "\$@" "\${RPATH_FLAGS[@]}"
else
    exec "\${REAL_CXX}" --sysroot=/ "\$@"
fi
EOF
chmod +x "${WRAPPER_BIN}/x86_64-conda-linux-gnu-g++"

for tool in gcc-ar gcc-ranlib gcc-nm ar ranlib nm ld strip objdump; do
    src="${ENV_DIR}/bin/x86_64-conda-linux-gnu-${tool}"
    if [[ -e "${src}" ]]; then
        ln -sf "${src}" "${WRAPPER_BIN}/x86_64-conda-linux-gnu-${tool}"
    fi
done

echo "Done."
echo "Add to PATH: export PATH=\"${WRAPPER_BIN}:${LOCAL_BIN}:\$PATH\""
"${WRAPPER_BIN}/x86_64-conda-linux-gnu-g++" --version | head -n 1
"${LOCAL_BIN}/cmake" --version 2>/dev/null || cmake --version | head -n 1
"${PYTHON_BIN}" -c "import lark, numpy, yaml, PIL; print('Python deps OK')"
