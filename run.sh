#!/bin/bash
# Run the port against the Steam copy. Extra environment (RT32_*) passes through.
# RT32_BIN=build-o2/BlackOpsSP runs another build of the same port. Log: logs/run.log (previous: logs/run.prev.log)
cd "$(dirname "$0")"
RES="$HOME/Library/Application Support/Steam/steamapps/common/Call of Duty Black Ops - OSX/CoDBlackOps.app/Contents/AppCoDSP.app/Contents/Resources"
[ -f logs/run.log ] && mv -f logs/run.log logs/run.prev.log   # keep the previous run (e.g. one with a fault)
exec timeout "${TIMEOUT:-90}" "${RT32_BIN:-build/BlackOpsSP}" orig.bin "$RES" > logs/run.log 2>&1
