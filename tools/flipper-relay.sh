#!/usr/bin/env bash
# PC side of the Mac Flipper bridge, run in WSL while tools/flipper-guest.sh has the guest up. It opens an OUTGOING ssh
# connection to the Mac, streams tools/flipper-bridge-mac.sh to it over stdin (nothing is installed on the Mac), and
# forwards the lines it prints to the guest's serial port on 127.0.0.1. This machine opens no port of its own.
#   tools/flipper-relay.sh --ssh me@my-mac --port /dev/cu.usbmodemflip_XXXX1 [--key OK] [--on carrying] [--off stopped]
#                          [--tcp-port 15555] [--max-per-second 5]
#   tools/flipper-relay.sh --local --input-file dump.txt --out-file sent.txt ...   test: the Mac script runs here
#   tools/flipper-relay.sh --stdin --out-file sent.txt ...                          test: hostile input on stdin
# The Mac is not trusted: only the exact lines "STATE <on>" and "STATE <off>" pass, lines over 64 bytes are dropped,
# bursts are coalesced under the rate limit (the latest state wins), and the off state is sent when the link ends.
# ssh runs key-only (BatchMode) with strict host-key checking: connect once by hand first to accept the Mac's key.
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mode='' dest='' port='' input='' out='' key=OK on=carrying off=stopped tcp_port=15555 rate=5
die() { echo "flipper-relay: $*" >&2; exit 2; }
while [ $# -gt 0 ]; do
    case $1 in
        --local|--stdin) mode=${1#--}; shift; continue ;;
    esac
    [ $# -ge 2 ] || die "missing value for $1"
    case $1 in
        --ssh) mode=ssh; dest=$2 ;;
        --port) port=$2 ;;
        --input-file) input=$2 ;;
        --out-file) out=$2 ;;
        --key) key=$2 ;;
        --on) on=$2 ;;
        --off) off=$2 ;;
        --tcp-port) tcp_port=$2 ;;
        --max-per-second) rate=$2 ;;
        *) die "unknown option $1" ;;
    esac
    shift 2
done
[[ $on =~ ^[a-z0-9_-]{1,31}$ && $off =~ ^[a-z0-9_-]{1,31}$ ]] || die "states must be 1 to 31 characters from a-z 0-9 _ -"
[ "$on" != "$off" ] || die "the on and off states must differ"
[[ $key =~ ^(Up|Down|Right|Left|OK|Back)$ ]] || die "key must be one of Up Down Right Left OK Back"
[[ $tcp_port =~ ^[0-9]{1,5}$ ]] && [ "$tcp_port" -ge 1024 ] && [ "$tcp_port" -le 65535 ] || die "tcp port must be 1024 to 65535"
[[ $rate =~ ^[0-9]{1,2}$ ]] && [ "$rate" -ge 1 ] || die "max-per-second must be 1 to 99"
args=(--key "$key" --on "$on" --off "$off")
case $mode in
    ssh)
        # Both values end up in a remote shell command line, so only these exact shapes are allowed.
        [[ $dest =~ ^[A-Za-z0-9._-]{1,32}@[A-Za-z0-9.-]{1,253}$ ]] || die "--ssh must be user@host"
        [[ $port =~ ^/dev/cu\.[A-Za-z0-9_.-]{1,64}$ ]] || die "--port must look like /dev/cu.usbmodemflip_XXXX1"
        src() { "${FLIPPER_SSH:-ssh}" -T -o BatchMode=yes -o StrictHostKeyChecking=yes -o ConnectTimeout=15 \
                    -o ServerAliveInterval=5 -o ServerAliveCountMax=3 "$dest" sh -s -- --port "$port" "${args[@]}" \
                    < "$root/tools/flipper-bridge-mac.sh"; } ;;
    local)
        [ -n "$input" ] || die "--local needs --input-file"
        src() { sh "$root/tools/flipper-bridge-mac.sh" --input-file "$input" "${args[@]}"; } ;;
    stdin) src() { cat; } ;;
    *) die "give --ssh user@host, --local or --stdin" ;;
esac

if [ -n "$out" ]; then exec 3>>"$out" || die "cannot write $out"
else exec 3<>"/dev/tcp/127.0.0.1/$tcp_port" || die "nothing listens on 127.0.0.1:$tcp_port (is flipper-guest.sh running?)"; fi

gap=$((1000000 / rate)) desired=$off sent='' last=0 forwarded=0 ignored=0
now() { local t=${EPOCHREALTIME/[.,]/}; echo $((10#$t)); }
send() {   # sends the wanted state if it changed and the rate allows; $1=force waits for the rate instead of skipping
    [ "$desired" != "$sent" ] || return 0
    local t; t=$(now)
    if [ $((t - last)) -lt $gap ]; then
        [ "${1:-}" = force ] || return 0
        sleep "$(printf '0.%06d' $((gap - (t - last))))"; t=$(now)
    fi
    printf 'STATE %s\n' "$desired" >&3 && sent=$desired last=$t forwarded=$((forwarded + 1))
    echo "flipper-relay: sent STATE $desired" >&2
}
take() {   # one complete line from the Mac
    if [ "$1" = "STATE $on" ]; then desired=$on
    elif [ "$1" = "STATE $off" ]; then desired=$off
    elif [ -n "$1" ]; then ignored=$((ignored + 1)); fi
}
send force
partial='' discard=0
while :; do
    chunk='' wait=0.2
    if [ "$desired" != "$sent" ]; then   # a state is pending: wake as soon as the rate allows it, not on the next line
        t=$(now); left=$((gap - (t - last))); [ $left -gt 10000 ] || left=10000
        wait=$(printf '%d.%06d' $((left / 1000000)) $((left % 1000000)))
    fi
    IFS= read -r -t "$wait" -n 65 chunk; rc=$?
    if [ $rc -gt 128 ]; then              # timeout: keep what arrived and wait for the rest of the line
        partial+=$chunk
        [ ${#partial} -le 64 ] || { partial='' discard=1 ignored=$((ignored + 1)); }
        send; continue
    fi
    [ $rc -eq 0 ] || { partial+=$chunk; [ $discard -eq 1 ] || take "$partial"; break; }   # end of the link
    line=$partial$chunk partial=''
    if [ ${#chunk} -eq 65 ] || [ ${#line} -gt 64 ]; then discard=1 ignored=$((ignored + 1)); continue; fi   # overlong: drop to the next newline
    if [ $discard -eq 1 ]; then discard=0; continue; fi
    take "$line"; send
done < <(src | stdbuf -o0 tr '\000' '\001')   # bash read drops NUL bytes; as \001 they make the line unequal instead
desired=$off; send force
echo "flipper-relay: link ended; $forwarded lines forwarded, $ignored ignored, state left at $off" >&2
