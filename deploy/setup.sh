#!/usr/bin/env bash
set -euo pipefail

REPO_URL="${REPO_URL:-git@github.com:AleSZLucero/SanBot.git}"
INSTALL_DIR="${INSTALL_DIR:-/opt/sanbot}"
STATE_DIR="${STATE_DIR:-/var/lib/sanbot}"
SERVICE_USER="${SERVICE_USER:-sanbot}"

if [[ "${EUID}" -ne 0 ]]; then
    echo "Error: run this script as root (e.g. sudo ./deploy/setup.sh)" >&2
    exit 1
fi

export DEBIAN_FRONTEND=noninteractive

echo "[1/8] Installing system, Clang/LLD, and QEMU build dependencies..."
apt-get update -qq
apt-get install -y --no-install-recommends \
    bc \
    bison \
    bzip2 \
    ca-certificates \
    ccache \
    clang \
    curl \
    diffutils \
    flex \
    git \
    b4 \
    libc6-dev \
    libclang-dev \
    libfdt-dev \
    libffi-dev \
    libglib2.0-dev \
    libpixman-1-dev \
    libslirp-dev \
    libsqlite3-dev \
    libcap-ng-dev \
    libattr1-dev \
    liburing-dev \
    libaio-dev \
    libnuma-dev \
    libseccomp-dev \
    libusb-1.0-0-dev \
    libgnutls28-dev \
    libzstd-dev \
    libcurl4-openssl-dev \
    libncurses-dev \
    lld \
    llvm \
    make \
    meson \
    ninja-build \
    pkgconf \
    python3 \
    python3-pip \
    python3-tomli \
    python3-venv \
    python3-yaml \
    zlib1g-dev

echo "[2/8] Creating dedicated '${SERVICE_USER}' user and persistent directories..."
if ! id -u "${SERVICE_USER}" >/dev/null 2>&1; then
    useradd --system --create-home --home-dir "${STATE_DIR}" --shell /bin/bash "${SERVICE_USER}"
fi

mkdir -p "${INSTALL_DIR}" "${STATE_DIR}/.ssh" "${STATE_DIR}/.ccache"
chmod 700 "${STATE_DIR}/.ssh"
chown -R "${SERVICE_USER}:${SERVICE_USER}" "${INSTALL_DIR}" "${STATE_DIR}"

echo "[3/8] Installing stable Rust toolchain & bindgen for QEMU Rust patches..."
sudo -u "${SERVICE_USER}" env \
    HOME="${STATE_DIR}" \
    RUSTUP_HOME="${STATE_DIR}/.rustup" \
    CARGO_HOME="${STATE_DIR}/.cargo" \
    bash -c '
        export PATH="${CARGO_HOME}/bin:${PATH}"
        if ! command -v rustc >/dev/null 2>&1; then
            curl --proto "=https" --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal --default-toolchain stable
        else
            rustup update stable --no-self-update
        fi
        if ! command -v bindgen >/dev/null 2>&1; then
            cargo install --locked bindgen-cli
        fi
    '

for bin in rustc cargo rustup bindgen; do
    if [[ -x "${STATE_DIR}/.cargo/bin/${bin}" ]]; then
        ln -sf "${STATE_DIR}/.cargo/bin/${bin}" "/usr/local/bin/${bin}"
    fi
done

echo "[4/8] Configuring SSH Deploy Key for tokenless GitHub Pages pushes..."
KEY_FILE="${STATE_DIR}/.ssh/id_ed25519"
if [[ ! -f "${KEY_FILE}" ]]; then
    sudo -u "${SERVICE_USER}" ssh-keygen -t ed25519 -N "" -C "sanbot@$(hostname)" -f "${KEY_FILE}"
fi

if [[ ! -f "${STATE_DIR}/.ssh/known_hosts" ]] || ! grep -q "github.com" "${STATE_DIR}/.ssh/known_hosts"; then
    ssh-keyscan -t ed25519 github.com >> "${STATE_DIR}/.ssh/known_hosts" 2>/dev/null
    chown "${SERVICE_USER}:${SERVICE_USER}" "${STATE_DIR}/.ssh/known_hosts"
    chmod 644 "${STATE_DIR}/.ssh/known_hosts"
fi

echo ""
echo "========================================================================"
echo "ACTION REQUIRED: Add this SSH public key as a GitHub Deploy Key"
echo "with 'Allow write access' enabled:"
echo "  https://github.com/AleSZLucero/SanBot/settings/keys"
echo ""
cat "${KEY_FILE}.pub"
echo "========================================================================"
echo ""

if [[ -t 0 ]]; then
    read -r -p "Press ENTER once the Deploy Key is added to GitHub (or Ctrl+C to finish later)..."
fi

echo "[5/8] Cloning or updating SanBot repository..."
if [[ ! -d "${INSTALL_DIR}/.git" ]]; then
    sudo -u "${SERVICE_USER}" env \
        GIT_SSH_COMMAND="ssh -i ${KEY_FILE} -o IdentitiesOnly=yes" \
        git clone "${REPO_URL}" "${INSTALL_DIR}"
else
    sudo -u "${SERVICE_USER}" env \
        GIT_SSH_COMMAND="ssh -i ${KEY_FILE} -o IdentitiesOnly=yes" \
        git -C "${INSTALL_DIR}" pull --rebase --autostash origin main
fi

sudo -u "${SERVICE_USER}" git -C "${INSTALL_DIR}" config user.name "SanBot"
sudo -u "${SERVICE_USER}" git -C "${INSTALL_DIR}" config user.email "AleSZLucero@github.com"

mkdir -p "${INSTALL_DIR}/docs/logs" "${INSTALL_DIR}/.sanbot-data"
chown -R "${SERVICE_USER}:${SERVICE_USER}" "${INSTALL_DIR}/docs" "${INSTALL_DIR}/.sanbot-data"

echo "[6/8] Building SanBot (C++20 release)..."
if [[ ! -d "${INSTALL_DIR}/build" ]]; then
    sudo -u "${SERVICE_USER}" meson setup "${INSTALL_DIR}/build" "${INSTALL_DIR}" --buildtype=release
else
    sudo -u "${SERVICE_USER}" meson setup --reconfigure "${INSTALL_DIR}/build" "${INSTALL_DIR}" --buildtype=release
fi
sudo -u "${SERVICE_USER}" ninja -C "${INSTALL_DIR}/build"
sudo -u "${SERVICE_USER}" "${INSTALL_DIR}/build/sanbot" --self-test

echo "[7/8] Calculating safe parallelism from available RAM..."
TOTAL_RAM_GB=$(awk '/MemTotal/ {printf "%d", $2/1024/1024}' /proc/meminfo)
NPROC=$(nproc)

MAX_MEM_JOBS=$(( TOTAL_RAM_GB > 2 ? (TOTAL_RAM_GB - 2) / 2 : 1 ))
SAFE_JOBS=$(( NPROC < MAX_MEM_JOBS ? NPROC : MAX_MEM_JOBS ))
SAFE_JOBS=$(( SAFE_JOBS < 1 ? 1 : SAFE_JOBS ))

echo "Detected ${NPROC} vCPUs and ${TOTAL_RAM_GB} GiB RAM -> configuring --jobs ${SAFE_JOBS}"

echo "[8/8] Installing and enabling systemd unit..."
install -m 0644 "${INSTALL_DIR}/deploy/sanbot.service" /etc/systemd/system/sanbot.service
sed -i "s/--jobs [0-9]\+/--jobs ${SAFE_JOBS}/g" /etc/systemd/system/sanbot.service

systemctl daemon-reload
systemctl enable --now sanbot.service

echo ""
echo "SanBot is live! Useful commands:"
echo "  systemctl status sanbot"
echo "  journalctl -u sanbot -f"
