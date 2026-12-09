#!/usr/bin/env bash
# Linux host pre-evaluation only. All output belongs in encrypted CI records.
set -euo pipefail
umask 077
work="$RUNNER_TEMP/comparison"
records="$RUNNER_TEMP/private/comparison"
case "${1:?prepare or run}" in
prepare)
    mkdir -p "$work" "$records"
    test "$(uname -m)" = aarch64
    test "$(git -C dsh-source rev-parse HEAD)" = f3921711322747984649517bff9067ccb578a318
    curl -fsSL --retry 3 https://bellard.org/tinyemu/tinyemu-2019-12-21.tar.gz -o "$work/tinyemu.tar.gz"
    echo "be8351f2121819b3172fcedce5cb1826fa12c87da1b7ed98f269d3e802a05555  $work/tinyemu.tar.gz" | sha256sum -c -
    headers="$(dirname "$(dirname "$(command -v node)")")/include/node"
    python3 dsh-source/runtime/ohos/linux/native/build.py --host-test \
        --source-archive "$work/tinyemu.tar.gz" --node-headers "$headers" \
        --cc /usr/bin/cc --output "$work/native"
    python3 tests/performance/prepare-roots.py dsh-source "$work" "$records"
    cp "$work/native/BUILD.json" "$records/tinyemu-build.json"
    python3 tests/performance/compare-backends.py --dsh-source "$PWD/dsh-source" \
        --work "$work" --uml "$RUNNER_TEMP/uml" --output "$records/preflight" \
        --backend tinyemu --repeats 1 --smoke
    ;;
run)
    python3 scripts/check-kernarium-link.py "$RUNNER_TEMP/uml/pure/libharmosail_linux.so"
    python3 tests/performance/compare-backends.py --dsh-source "$PWD/dsh-source" \
        --work "$work" --uml "$RUNNER_TEMP/uml" --output "$records" --repeats 3
    ;;
*) exit 2 ;;
esac
