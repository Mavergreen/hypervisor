# Sourced. wired_check BEFORE AFTER LIMIT TRY: judges one reading of wired
# pages around something that must leave none behind. Returns 0 if they agree
# within LIMIT; 1 to measure again: a small miss, which the kernel's own
# one-off growth can cause; 2 to fail: a third miss, or one of 1000 pages or
# more, which is not small change even if it happens once.
wired_check() {
    [ -n "$1" ] && [ -n "$2" ] || { echo "no reading of wired pages"; return 2; }
    wired_d=$(($2 - $1)); [ $wired_d -ge 0 ] || wired_d=$((-wired_d))
    [ $wired_d -gt $3 ] || return 0
    echo "wired pages went from $1 to $2, try $4"
    [ $wired_d -lt 1000 ] && [ $4 -lt 3 ] && return 1
    return 2
}
