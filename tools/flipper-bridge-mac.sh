#!/bin/sh
# Mac side of the Flipper bridge: reads the Flipper Zero's `input dump` button events from its USB serial port and prints
# `STATE <on>` while the chosen button is held, `STATE <off>` when it is released. Plain POSIX sh, stty and awk, as macOS
# ships them: nothing to install. Normally sent over ssh by tools/flipper-relay.sh, which re-checks every line it prints.
#   sh flipper-bridge-mac.sh --port /dev/cu.usbmodemflip_XXXX1 [--key OK] [--on carrying] [--off stopped]
#   sh flipper-bridge-mac.sh --input-file dump.txt ...        test: a recorded transcript instead of the port
# Only the two fixed lines are ever printed; nothing the Flipper sends is forwarded. Event lines must match the firmware's
# format exactly ("key: <Key> type: <Type>", flipperzero-firmware applications/services/input/input_cli.c); lines over
# 64 characters are dropped. It starts with the off state and ends with it, so a lost link never leaves the state on.
set -u
port='' input='' key=OK on=carrying off=stopped
die() { echo "flipper-bridge-mac: $*" >&2; exit 2; }
while [ $# -gt 0 ]; do
    [ $# -ge 2 ] || die "missing value for $1"
    case $1 in
        --port) port=$2 ;;
        --input-file) input=$2 ;;
        --key) key=$2 ;;
        --on) on=$2 ;;
        --off) off=$2 ;;
        *) die "unknown option $1" ;;
    esac
    shift 2
done
tok() { case $1 in ''|*[!a-z0-9_-]*) return 1 ;; esac; [ ${#1} -le 31 ]; }   # case, not grep: grep matches line by line
tok "$on" && tok "$off" || die "states must be 1 to 31 characters from a-z 0-9 _ -"
[ "$on" != "$off" ] || die "the on and off states must differ"
case $key in Up|Down|Right|Left|OK|Back) ;; *) die "key must be one of Up Down Right Left OK Back" ;; esac

filter() {
    LC_ALL=C awk -v key="$key" -v on="$on" -v off="$off" '
        function send(s) { if (s != sent) { print "STATE " s; fflush(); sent = s } }
        BEGIN { send(off) }
        { sub(/\r$/, "") }
        length($0) > 64 { next }
        $0 ~ /^key: (Up|Down|Right|Left|OK|Back) type: (Press|Release|Short|Long|Repeat)$/ {
            if ($2 != key) next
            if ($4 == "Press") send(on); else if ($4 == "Release") send(off)
        }
        END { send(off) }'
}

if [ -n "$input" ]; then
    [ -z "$port" ] || die "give --port or --input-file, not both"
    [ -f "$input" ] || die "no such transcript: $input"
    filter < "$input"
    exit 0
fi
[ -n "$port" ] || die "give --port (ls /dev/cu.usbmodemflip*) or --input-file"
case $port in /dev/cu.*) ;; *) false ;; esac && case ${port#/dev/cu.} in ''|*[!A-Za-z0-9_.-]*) false ;; esac && [ ${#port} -le 72 ] || die "port must look like /dev/cu.usbmodemflip_XXXX1"
[ -c "$port" ] || die "no such serial device: $port (is qFlipper closed?)"
exec 3<>"$port" || die "cannot open $port"
stty -f "$port" 230400 raw -echo 2>/dev/null || stty -F "$port" 230400 raw -echo 2>/dev/null
trap 'printf "\003" >&3 2>/dev/null; echo "STATE $off"' INT TERM HUP
printf 'input dump\r' >&3
filter <&3
