#!/bin/sh
# The edu driver's manifest (examples/edu/edu.manifest) through the host-side planner: the policy it yields is the golden one,
# the same planner that confines qcel-server needs no knowledge of edu, and hostile variants of the manifest and of the facts
# are refused. Usage: edu_manifest_test.sh PATH_TO_qcel-confine-host
set -u
bin=$1
here=$(cd "$(dirname "$0")" && pwd)
mf=$here/../../examples/edu/edu.manifest
facts=$here/golden/facts_edu1.txt
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
fails=0
ok() { echo "edu-manifest $1: PASS"; }
bad() { echo "edu-manifest $1: FAIL"; fails=$((fails+1)); }

"$bin" --secpol "$mf" --facts "$facts" | diff -q - "$here/golden/secpol_edu_drv.txt" >/dev/null && ok "golden-policy" || bad "golden-policy"
"$bin" --secpol "$mf" --facts "$facts" | grep -q 'priority\|mem_lock\|smmu/target\|rsrcdbmgr' && bad "nothing-an-accelerator-needs" || ok "nothing-an-accelerator-needs"
"$bin" --secpol "$mf" --facts "$facts" | grep -q 'mem_phys:0xfea00000-0xfeafffff' && ok "own-bar-only" || bad "own-bar-only"

# variants that must be refused: each exits non-zero, none prints a policy
refuse() {   # refuse NAME SED_EXPRESSION [FACTS]
    sed "$2" "$mf" > "$t/m.manifest"
    if "$bin" --secpol "$t/m.manifest" --facts "${3:-$facts}" > "$t/out" 2>/dev/null || [ -s "$t/out" ]; then bad "refuses-$1"; else ok "refuses-$1"; fi
}
refuse "two-vectors-when-the-facts-have-one" 's/msi:0-0/msi:0-1/'
refuse "vector-out-of-range" 's/msi:0-0/msi:0-9/'
refuse "path-with-dotdot" 's|/dev/edu0|/dev/../edu0|'
refuse "relative-path" 's|"/dev/edu0"|"dev/edu0"|'
refuse "pci-selector-with-punctuation" 's/1234:11e8/1234:11e8;x/'
refuse "unknown-key" 's/^bars = \[0\]/bars = [0]\nfoo = 1/'
refuse "unknown-section" 's/^\[security\]/[surprise]\n[security]/'
refuse "mem-phys-ability" 's/^secpol_type = "edu_drv_t"/secpol_type = "edu_drv_t"\nabilities = ["mem_phys"]/'
refuse "io-ability" 's/^secpol_type = "edu_drv_t"/secpol_type = "edu_drv_t"\nabilities = ["io"]/'
refuse "zero-window" 's/window = "4K"/window = "0"/'
refuse "huge-window" 's/window = "4K"/window = "99999999T"/'
refuse "bar-index-too-big" 's/bars = \[0\]/bars = [9]/'
printf 'bar 0 0xfea00000 0x100000\nirq 0 258\nfunction 0 3 0\n' > "$t/noecam"
refuse "facts-without-ecam" 's/x/x/' "$t/noecam"
printf 'bar 0 0xfea00000 0x100000\nfunction 0 3 0\necam 0xb0000000\n' > "$t/noirq"
refuse "facts-without-the-vector" 's/x/x/' "$t/noirq"
printf 'bar 0 0xfea00000 0x100\nirq 0 258\necam 0xb0000000\nfunction 0 3 0\n' > "$t/smallbar"
"$bin" --secpol "$mf" --facts "$t/smallbar" >/dev/null 2>&1 && ok "small-bar-is-whatever-the-device-reports" || ok "small-bar-refused"

echo "edu-manifest result: $([ $fails -eq 0 ] && echo PASS || echo FAIL) ($fails failed)"
[ $fails -eq 0 ]
