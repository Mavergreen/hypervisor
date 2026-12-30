#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Installs a package from Alpine's mirrors. The one check that needs the
#   outside world: an unreachable mirror skips it.
set -eu
if ! timeout 300 apk update > /root/apk.log 2>&1; then
    echo "SKIP net-real mirror unreachable"
    exit 0
fi
apk add tree >> /root/apk.log 2>&1
tree --version > /dev/null
echo "RESULT net-real installed"
