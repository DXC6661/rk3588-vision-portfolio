#!/usr/bin/env bash
# One-shot setup on Ubuntu 22.04 VM:
# 1. Sync librknnrt.so v2.3.0 from Orange Pi 5
# 2. Fetch official Rockchip rknn_api.h v2.3.0
# 3. Create ~/rknn-env venv and install rknn-toolkit2==2.3.0 (Tsinghua PyPI mirror)
set -euo pipefail

BOARD="${1:?Usage: $0 orangepi@<board-ip>}"
RKNN_DIR="$HOME/embedded/rknn"
mkdir -p "$RKNN_DIR/include" "$RKNN_DIR/lib" "$HOME/embedded/models"

echo "=== [1/3] Syncing /usr/lib/librknnrt.so from $BOARD ==="
scp "$BOARD:/usr/lib/librknnrt.so" "$RKNN_DIR/lib/librknnrt.so"
ls -lh "$RKNN_DIR/lib/librknnrt.so"

echo "=== [2/3] Fetching official Rockchip rknn_api.h v2.3.0 ==="
HDR="$RKNN_DIR/include/rknn_api.h"
if [[ ! -s "$HDR" ]] || ! grep -q "rknn_set_core_mask" "$HDR"; then
    for url in \
        "https://cdn.jsdelivr.net/gh/airockchip/rknn-toolkit2@v2.3.0/rknpu2/runtime/Linux/librknn_api/include/rknn_api.h" \
        "https://raw.githubusercontent.com/airockchip/rknn-toolkit2/v2.3.0/rknpu2/runtime/Linux/librknn_api/include/rknn_api.h" \
        "https://fastly.jsdelivr.net/gh/airockchip/rknn-toolkit2@v2.3.0/rknpu2/runtime/Linux/librknn_api/include/rknn_api.h"; do
        echo "Trying $url ..."
        if curl -fsSL --connect-timeout 10 --max-time 30 "$url" -o "$HDR.tmp" && grep -q "rknn_set_core_mask" "$HDR.tmp"; then
            mv "$HDR.tmp" "$HDR"
            break
        fi
        rm -f "$HDR.tmp"
    done
fi
grep -q "rknn_set_core_mask" "$HDR" || { echo "ERROR: Failed to fetch rknn_api.h" >&2; exit 1; }
echo "OK: $HDR ($(wc -c < "$HDR") bytes)"

echo "=== [3/3] Setting up Python 3.10 venv + rknn-toolkit2==2.3.0 ==="
if [[ ! -x "$HOME/rknn-env/bin/python" ]]; then
    python3 -m venv "$HOME/rknn-env" || {
        echo "Installing python3.10-venv..."
        sudo apt-get update && sudo apt-get install -y python3.10-venv
        python3 -m venv "$HOME/rknn-env"
    }
fi
"$HOME/rknn-env/bin/pip" install -U pip -i https://pypi.tuna.tsinghua.edu.cn/simple
"$HOME/rknn-env/bin/pip" install "rknn-toolkit2==2.3.0" "onnx==1.16.1" "numpy<2" -i https://pypi.tuna.tsinghua.edu.cn/simple
"$HOME/rknn-env/bin/python" -c "from rknn.api import RKNN; print('RKNN-Toolkit2 2.3.0 READY!')"
