#!/bin/sh
# After a reboot: what disk-write left.
set -eu
a=$(sha256sum /root/w)
echo "RESULT disk-reread ${a%% *}"
