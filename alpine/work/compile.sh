#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Builds Lua the same way every time and hashes the program.
set -eu
rm -rf /root/build && mkdir /root/build && cd /root/build
tar xzf /work/lua.tar.gz
cd lua-*
SOURCE_DATE_EPOCH=0 make -s linux > /root/build/log 2>&1 || { tail -5 /root/build/log; exit 1; }
[ "$(./src/lua -e 'print(6*7)')" = 42 ]
a=$(sha256sum src/lua)
echo "RESULT compile ${a%% *}"
