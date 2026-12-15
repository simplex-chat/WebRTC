#!/usr/bin/env bash
set -euo pipefail

TARGET="${1:?usage: scripts/build-lib.sh <android-arm64|android-arm|android-x64|linux-x64|linux-arm64>}"
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WEBRTC_DIR="${ROOT_DIR}/webrtc"
SRC_DIR="${WEBRTC_DIR}/src"
WEBRTC_JAVA_DIR="${ROOT_DIR}/third_party/webrtc-java"
JNI_INCLUDE_DIR="${WEBRTC_JAVA_DIR}/webrtc-jni/src/main/cpp/dependencies/jni-voithos/include/jni"
OUT_DIR="${ROOT_DIR}/out/${TARGET}"
LLVM_BIN="${SRC_DIR}/third_party/llvm-build/Release+Asserts/bin"
COMMON_GN_ARGS='is_debug=false is_component_build=false rtc_include_tests=false rtc_build_examples=false rtc_build_tools=false rtc_enable_protobuf=false'
DESKTOP_GN_ARGS='treat_warnings_as_errors=false rtc_use_perfetto=false rtc_rust=false use_rtti=true rtc_use_h264=false rtc_use_h265=true symbol_level=0'
LINUX_GN_ARGS="rtc_use_pipewire=true simplex_jni_include_dirs=[\"${JNI_INCLUDE_DIR}\",\"${JNI_INCLUDE_DIR}/linux\"] ${DESKTOP_GN_ARGS}"
WEBRTC_JAVA_EXTRA_TARGETS='api/video:adapted_video_track_source api/video:video_adapter api/video:video_broadcaster api:frame_transformer_factory'
ANDROID_SDK_DIR="${SRC_DIR}/third_party/android_sdk/public"
ANDROID_BUILD_TOOLS="${ANDROID_SDK_DIR}/build-tools/37.0.0"
ANDROID_JAR="${ANDROID_SDK_DIR}/platforms/android-37.2/android.jar"
ADB="${ANDROID_SDK_DIR}/platform-tools/adb"
JDK_BIN="${SRC_DIR}/third_party/jdk/current/bin"
ANDROID_IMAGE_URL='https://dl.google.com/android/repository/sys-img/android/x86_64-26_r01.zip'
ANDROID_IMAGE_SHA256='78a79eb02751b19b6626b785f05d5b0ab3a283596fe9d29e54905090a36fe77d'

GCLIENT_TARGET_CPU=
TESTS=
case "$TARGET" in
  android-arm64)
    GCLIENT_TARGET_OS=android
    GN_OUT="out/${TARGET}"
    GN_ARGS='target_os="android" target_cpu="arm64" android_static_analysis="off"'
    ;;
  android-arm)
    GCLIENT_TARGET_OS=android
    GN_OUT="out/${TARGET}"
    GN_ARGS='target_os="android" target_cpu="arm" arm_version=7 android_static_analysis="off"'
    ;;
  android-x64)
    GCLIENT_TARGET_OS=android
    GN_OUT="out/${TARGET}"
    GN_ARGS='target_os="android" target_cpu="x64" android_static_analysis="off"'
    TESTS=sx_webrtc_tests
    ;;
  linux-x64)
    GCLIENT_TARGET_OS=linux
    CPU=x64
    GN_OUT="out/${CPU}"
    GN_ARGS="target_cpu=\"x64\" ${LINUX_GN_ARGS}"
    TESTS=sx_webrtc_tests
    CLASSIFIER=linux-x86_64
    TRIPLE=x86_64-linux-gnu
    SYSROOT_ARCH=amd64
    ;;
  linux-arm64)
    GCLIENT_TARGET_OS=linux
    GCLIENT_TARGET_CPU=arm64
    CPU=arm64
    GN_OUT="out/${CPU}"
    GN_ARGS="target_cpu=\"arm64\" custom_toolchain=\"//build/toolchain/linux:clang_arm64\" ${LINUX_GN_ARGS}"
    CLASSIFIER=linux-aarch64
    TRIPLE=aarch64-linux-gnu
    SYSROOT_ARCH=arm64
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
  unexpected="$(grep -v -E '^(JNI_OnLoad|JNI_OnUnload|Java_.+)$' <<< "$exports" || true)"
  if [ -n "$unexpected" ]; then
    echo "$1 exports symbols other than JNI_OnLoad, JNI_OnUnload and Java_*:" >&2
    echo "$unexpected" >&2
    exit 1
  fi
  if ! grep -qx JNI_OnLoad <<< "$exports"; then
    echo "$1 does not export JNI_OnLoad" >&2
    exit 1
  fi
  echo "$1 exports $(grep -c '^Java_' <<< "$exports") Java_* symbols"
}

gn_deps() {
  (cd "$SRC_DIR" && gn desc "$GN_OUT" "$1" deps --root-target=//simplex) | sort
}

check_upstream_deps() {
  local upstream ours missing
  upstream="$(gn_deps //sdk/android:libjingle_peerconnection_so)"
  ours="$(gn_deps //simplex:webrtc-simplex)"
  missing="$(comm -23 <(echo "$upstream") <(echo "$ours"))"
  if [ -n "$missing" ]; then
    echo "//simplex:webrtc-simplex lacks dependencies of //sdk/android:libjingle_peerconnection_so:" >&2
    echo "$missing" >&2
    exit 1
  fi
}

check_jar_classes() {
  local unexpected missing
  unexpected="$(unzip -Z1 "$1" | grep -v -E '^(J|org/jni_zero|org/webrtc)/' || true)"
  missing="$(comm -23 <(unzip -Z1 "$2" | sort) <(unzip -Z1 "$1" | sort))"
  if [ -n "$unexpected" ]; then
    echo "$1 has classes outside org.webrtc, org.jni_zero and J:" >&2
    echo "$unexpected" >&2
    exit 1
  fi
  if [ -n "$missing" ]; then
    echo "$1 lacks classes of $2:" >&2
    echo "$missing" >&2
    exit 1
  fi
}

archive_objects() {
  rm -f "$1"
  find "$2" -name '*.o' -print0 | xargs -0 "${LLVM_BIN}/llvm-ar" rcs "$1"
}

sync_webrtc() {
  export PATH="${ROOT_DIR}/third_party/depot_tools:${PATH}"
  export DEPOT_TOOLS_UPDATE=0
  export DEPOT_TOOLS_METRICS=0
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
  if [ -n "$GCLIENT_TARGET_CPU" ]; then
    echo "target_cpu = [\"${GCLIENT_TARGET_CPU}\"]" >> "${WEBRTC_DIR}/.gclient"
  fi
  git -C "$SRC_DIR" checkout -- .
  (cd "$WEBRTC_DIR" && gclient sync --no-history)
}

build_webrtc() {
  rm -rf "${SRC_DIR}/simplex"
  cp -R "${ROOT_DIR}/simplex" "${SRC_DIR}/simplex"
  (cd "$SRC_DIR" && gn gen "$GN_OUT" --root-target=//simplex --args="${COMMON_GN_ARGS} ${GN_ARGS}")
  (cd "$SRC_DIR" && autoninja -k 0 -C "$GN_OUT" simplex "$@")
}

build_android() {
  git -C "$ROOT_DIR" submodule update --init --checkout --depth 1 webrtc/src third_party/depot_tools
  sync_webrtc
  build_webrtc ${TESTS:+simplex:$TESTS}
  check_upstream_deps
  cp "${SRC_DIR}/${GN_OUT}/libwebrtc-simplex.so" "${SRC_DIR}/${GN_OUT}/lib.java/simplex/libwebrtc-simplex.jar" "$OUT_DIR"
  check_jni_exports "${OUT_DIR}/libwebrtc-simplex.so"
  check_jar_classes "${OUT_DIR}/libwebrtc-simplex.jar" "${SRC_DIR}/${GN_OUT}/lib.java/sdk/android/libwebrtc.jar"
  if [ -n "$TESTS" ]; then
    test_android
  fi
}

build_test_apk() {
  local apk_dir="$1"
  local test_src="${ROOT_DIR}/simplex/test/android"
  local sources classes
  mapfile -t sources < <(find "$test_src" -name '*.java')
  mkdir -p "${apk_dir}/classes" "${apk_dir}/dex" "${apk_dir}/lib/x86_64"
  "${JDK_BIN}/javac" --release 11 -classpath "${ANDROID_JAR}:${OUT_DIR}/libwebrtc-simplex.jar" -d "${apk_dir}/classes" "${sources[@]}"
  mapfile -t classes < <(find "${apk_dir}/classes" -name '*.class')
  "${JDK_BIN}/java" -cp "${ANDROID_BUILD_TOOLS}/lib/d8.jar" com.android.tools.r8.D8 --min-api 26 --lib "$ANDROID_JAR" \
    --output "${apk_dir}/dex" "${OUT_DIR}/libwebrtc-simplex.jar" "${classes[@]}"
  "${ANDROID_BUILD_TOOLS}/aapt2" link -o "${apk_dir}/unaligned.apk" --manifest "${test_src}/AndroidManifest.xml" -I "$ANDROID_JAR"
  cp "${OUT_DIR}/libwebrtc-simplex.so" "${apk_dir}/lib/x86_64"
  (cd "${apk_dir}/dex" && zip -q ../unaligned.apk classes*.dex)
  (cd "$apk_dir" && zip -q -r unaligned.apk lib)
  "${ANDROID_BUILD_TOOLS}/zipalign" -f 4 "${apk_dir}/unaligned.apk" "${apk_dir}/aligned.apk"
  "${JDK_BIN}/java" -jar "${ANDROID_BUILD_TOOLS}/lib/apksigner.jar" sign --ks "${SRC_DIR}/build/android/chromium-debug.keystore" \
    --ks-pass pass:chromium --ks-key-alias chromiumdebugkey --out "${apk_dir}/test.apk" "${apk_dir}/aligned.apk"
}

start_emulator() {
  local test_dir="$1"
  local image_dir="${ANDROID_SDK_DIR}/system-images/android-26/default"
  local avd_dir="${test_dir}/avd"
  curl -fsSL --retry 3 -o "${test_dir}/image.zip" "$ANDROID_IMAGE_URL"
  echo "${ANDROID_IMAGE_SHA256}  ${test_dir}/image.zip" | sha256sum -c
  rm -rf "$image_dir"
  unzip -q "${test_dir}/image.zip" -d "$image_dir"
  rm "${test_dir}/image.zip"
  mkdir -p "${avd_dir}/sx.avd"
  printf '%s\n' "path=${avd_dir}/sx.avd" target=android-26 > "${avd_dir}/sx.ini"
  printf '%s\n' abi.type=x86_64 hw.cpu.arch=x86_64 hw.ramSize=2048 image.sysdir.1=system-images/android-26/default/x86_64/ \
    > "${avd_dir}/sx.avd/config.ini"
  ANDROID_SDK_ROOT="$ANDROID_SDK_DIR" ANDROID_AVD_HOME="$avd_dir" "${ANDROID_SDK_DIR}/emulator/emulator" -avd sx \
    -no-window -no-audio -no-boot-anim -no-snapshot -gpu swiftshader_indirect > "${test_dir}/emulator.log" 2>&1 &
  if ! timeout 600 "$ADB" wait-for-device shell 'while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 2; done'; then
    cat "${test_dir}/emulator.log"
    exit 1
  fi
}

test_android() {
  local test_dir="${ROOT_DIR}/out/test-${TARGET}"
  local result
  rm -rf "$test_dir"
  mkdir -p "$test_dir"
  build_test_apk "${test_dir}/apk"
  start_emulator "$test_dir"
  "$ADB" push "${SRC_DIR}/${GN_OUT}/${TESTS}" /data/local/tmp/
  "$ADB" shell "/data/local/tmp/${TESTS}"
  "$ADB" install "${test_dir}/apk/test.apk"
  result="$("$ADB" shell am instrument -w chat.simplex.webrtc.test/.LibraryTest | tr -d '\r')"
  echo "$result"
  if ! grep -qx 'INSTRUMENTATION_CODE: -1' <<< "$result"; then
    "$ADB" logcat -d -t 500
    exit 1
  fi
}

build_webrtc_java_classes() {
  local classes="${OUT_DIR}/classes"
  local sources
  mapfile -t sources < <(find "${WEBRTC_JAVA_DIR}/webrtc/src/main/java" -name '*.java')
  javac --release 11 -d "$classes" "${sources[@]}"
  cp -R "${WEBRTC_JAVA_DIR}/webrtc/src/main/resources/." "$classes"
  jar --create --file "${OUT_DIR}/webrtc-java.jar" -C "$classes" .
  rm -rf "$classes"
}

build_linux() {
  git -C "$ROOT_DIR" submodule update --init --checkout --depth 1 webrtc/src third_party/depot_tools third_party/webrtc-java
  sync_webrtc
  git -C "$SRC_DIR" apply \
    "${WEBRTC_JAVA_DIR}"/webrtc-jni/src/main/cpp/dependencies/webrtc/patches/common/*.patch \
    "${WEBRTC_JAVA_DIR}"/webrtc-jni/src/main/cpp/dependencies/webrtc/patches/linux/*.patch
  build_webrtc obj/libwebrtc.a obj/buildtools/third_party/libc++/libc++.a obj/buildtools/third_party/libc++abi/libc++abi.a ${TESTS:+simplex:$TESTS}

  local obj_dir="${SRC_DIR}/${GN_OUT}/obj"
  local target
  for target in $WEBRTC_JAVA_EXTRA_TARGETS; do
    archive_objects "${obj_dir}/lib${target##*:}.a" "${obj_dir}/${target/://}"
  done
  archive_objects "${obj_dir}/libc++.a" "${obj_dir}/buildtools/third_party/libc++/libc++"
  archive_objects "${obj_dir}/libc++abi.a" "${obj_dir}/buildtools/third_party/libc++abi/libc++abi"
  archive_objects "${obj_dir}/libsx_jsoncpp.a" "${obj_dir}/third_party/jsoncpp/jsoncpp"

  git -C "$WEBRTC_JAVA_DIR" checkout -- .
  git -C "$WEBRTC_JAVA_DIR" apply "${ROOT_DIR}"/patches/webrtc-java/*.patch
  local jni_linux_dir="${WEBRTC_JAVA_DIR}/webrtc-jni/src/main/cpp/dependencies/webrtc/linux"
  python3 "${jni_linux_dir}/sysroot/install-sysroot.py" --arch="$SYSROOT_ARCH"
  local jni_build_dir="${ROOT_DIR}/out/jni-${TARGET}"
  rm -rf "$jni_build_dir"
  cmake -S "${WEBRTC_JAVA_DIR}/webrtc-jni/src/main/cpp" -B "$jni_build_dir" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux \
    -DCMAKE_SYSTEM_PROCESSOR="${TRIPLE%%-*}" \
    -DCMAKE_C_COMPILER="${LLVM_BIN}/clang" \
    -DCMAKE_CXX_COMPILER="${LLVM_BIN}/clang++" \
    -DCMAKE_AR="${LLVM_BIN}/llvm-ar" \
    -DCMAKE_C_FLAGS="--target=${TRIPLE}" \
    -DCMAKE_CXX_FLAGS="--target=${TRIPLE}" \
    -DCMAKE_SHARED_LINKER_FLAGS="-fuse-ld=lld -Wl,--version-script=${ROOT_DIR}/simplex/jni_exports.lst -Wl,--whole-archive ${obj_dir}/simplex/libsx_webrtc.a -Wl,--no-whole-archive ${obj_dir}/libsx_jsoncpp.a" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DDEFERRED_SYSROOT="${jni_linux_dir}/debian_bullseye_${SYSROOT_ARCH}-sysroot" \
    -DTARGET_CPU="$CPU" \
    -DWEBRTC_TOOLCHAIN_FILE= \
    -DWEBRTC_SRC_DIR="$WEBRTC_DIR" \
    -DWEBRTC_PREBUILT=TRUE \
    -DOUTPUT_NAME_SUFFIX="$CLASSIFIER"
  cmake --build "$jni_build_dir" --parallel
  cp "${jni_build_dir}/libwebrtc-java-${CLASSIFIER}.so" "$OUT_DIR"
  check_jni_exports "${OUT_DIR}/libwebrtc-java-${CLASSIFIER}.so"
  build_webrtc_java_classes
  if [ -n "$TESTS" ]; then
    "${SRC_DIR}/${GN_OUT}/${TESTS}"
  fi
}

rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"
case "$TARGET" in
  android-*) build_android ;;
  linux-*) build_linux ;;
esac
ls -l "$OUT_DIR"
(cd "$OUT_DIR" && sha256sum *)
