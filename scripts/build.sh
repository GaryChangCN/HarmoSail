#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
studio=${DEVECO_HOME:-/Applications/DevEco-Studio.app/Contents}
export DEVECO_SDK_HOME=${DEVECO_SDK_HOME:-$studio/sdk}
if [ -x "$studio/bin/hvigorw" ]; then
    export PATH="$studio/bin:$studio/tool/node/bin:$PATH"
else
    export PATH="$studio/tools/node/bin:$studio/tools/ohpm/bin:$studio/tools/hvigor/bin:$PATH"
fi
python3 scripts/prepare-image.py
ohpm install
hvigorw --mode module -p product=default -p module=entry@default -p buildMode=debug assembleHap --no-daemon
