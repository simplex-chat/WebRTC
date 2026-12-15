#!/usr/bin/env bash
set -euo pipefail

TARGET="${1:?usage: scripts/build-lib.sh <android-arm64|android-arm>}"
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WEBRTC_DIR="${ROOT_DIR}/webrtc"
SRC_DIR="${WEBRTC_DIR}/src"
OUT_DIR="${ROOT_DIR}/out/${TARGET}"
COMMON_GN_ARGS='is_debug=false is_component_build=false rtc_include_tests=false rtc_build_examples=false rtc_build_tools=false rtc_enable_protobuf=false'

case "$TARGET" in
  android-arm64)
    GCLIENT_TARGET_OS=android
    GN_ARGS='target_os="android" target_cpu="arm64" android_static_analysis="off"'
    ;;
  android-arm)
    GCLIENT_TARGET_OS=android
    GN_ARGS='target_os="android" target_cpu="arm" arm_version=7 android_static_analysis="off"'
    ;;
  *)
    echo "unknown target: ${TARGET}" >&2
    exit 1
    ;;
esac

check_jni_exports() {
  local exports unexpected
  exports="$(readelf --dyn-syms --wide "$1" \
    | awk '$1 ~ /^[0-9]+:$/ && $5 != "LOCAL" && $7 != "UND" { sub(/@.*/, "", $8); print $8 }')"
  unexpected="$(grep -v -E '^(JNI_OnLoad|Java_.+)$' <<< "$exports" || true)"
  if [ -n "$unexpected" ]; then
    echo "$1 exports symbols other than JNI_OnLoad and Java_*:" >&2
    echo "$unexpected" >&2
    exit 1
  fi
  if ! grep -qx JNI_OnLoad <<< "$exports"; then
    echo "$1 does not export JNI_OnLoad" >&2
    exit 1
  fi
}

git -C "$ROOT_DIR" submodule update --init --depth 1 webrtc/src third_party/depot_tools

export PATH="${ROOT_DIR}/third_party/depot_tools:${PATH}"
export DEPOT_TOOLS_UPDATE=0
ensure_bootstrap

cat > "${WEBRTC_DIR}/.gclient" <<EOF
solutions = [
  {
    "name": "src",
    "url": "https://webrtc.googlesource.com/src.git",
    "deps_file": "DEPS",
    "managed": False,
    "custom_deps": {},
    "custom_vars": {"checkout_instrumented_libraries": False},
    "custom_hooks": [{"name": ""}],
  },
]
target_os = ["${GCLIENT_TARGET_OS}"]
EOF
(cd "$WEBRTC_DIR" && gclient sync --no-history --shallow)

rm -rf "${SRC_DIR}/simplex"
cp -R "${ROOT_DIR}/simplex" "${SRC_DIR}/simplex"

cd "$SRC_DIR"
gn gen "out/${TARGET}" --root-target=//simplex --args="${COMMON_GN_ARGS} ${GN_ARGS}"
autoninja -C "out/${TARGET}" simplex

rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"
cp "out/${TARGET}/libwebrtc-simplex.so" "out/${TARGET}/lib.java/sdk/android/libwebrtc.jar" "$OUT_DIR"
check_jni_exports "${OUT_DIR}/libwebrtc-simplex.so"
