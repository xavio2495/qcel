#!/bin/bash
# The two host tools the secure suite builds, with the exact flags it uses: ci/check.sh builds them through this same script, so a
# build the secure suite cannot do cannot pass the host gate. Usage: host-tools.sh OUTDIR  (writes OUTDIR/fragment and OUTDIR/confine-host)
root=$(cd "$(dirname "$0")/.." && pwd); out=$1
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$out/fragment" "$root/ci/secpol_fragment.c" "$root"/confine/*.c || exit 2
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$out/confine-host" "$root/confine/qnx/main.c" "$root"/confine/*.c || exit 2
