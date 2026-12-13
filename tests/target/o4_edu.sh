#!/bin/ksh
# O4 on target: a second, non-accelerator driver under qcel-confine with its OWN manifest (examples/edu/edu.manifest), with no
# change to the launcher or its manifest parser. Counts and statuses only. Prints "O4 <check>: PASS|FAIL".
ksh /proc/boot/mkstamps.sh /tmp/o4stamps edu || echo "O4 stamps: FAIL"
C="/proc/boot/qcel-confine /tmp/o4stamps/edu.manifest --"
D=/dev/edu0
fails=0
check() { name=$1; shift; if eval "$@" >/dev/null 2>&1; then echo "O4 $name: PASS"; else echo "O4 $name: FAIL"; fails=$((fails+1)); fi; }
ask() { echo "$1" > $D && cat $D; }

slay -f edu-drv >/dev/null 2>&1; sleep 1

# what the launcher derives for this manifest: its BAR, its one vector, nothing an accelerator would need
/proc/boot/qcel-confine --plan /proc/boot/edu.manifest > /tmp/o4.plan 2>&1
check o4-plan-has-its-bar-and-one-vector "grep -q '^mem_phys' /tmp/o4.plan && [ \"\$(grep -c '^interrupt' /tmp/o4.plan)\" = 1 ]"
check o4-plan-has-nothing-for-an-accelerator "! grep -q 'priority\\|mem_lock\\|smmu/target\\|rsrcdbmgr' /tmp/o4.plan"
check o4-plan-has-the-iommu-ability "grep -q '^ability smmu/attach' /tmp/o4.plan"

# the driver's own checks, launched confined
$C /proc/boot/edu-drv --selftest > /tmp/o4.self 2>/tmp/o4.err
check o4-selftest-passes "grep -q '^EDU result: PASS' /tmp/o4.self"
check o4-eight-checks-ran "[ \"\$(grep '^EDU .*: PASS' /tmp/o4.self | grep -vc '^EDU result')\" = 8 ]"
check o4-blocked-dma-was-reported-and-logged "grep -q 'window: DMA blocked' /tmp/o4.err"
check o4-no-surprise-failure "! grep -q ': FAIL' /tmp/o4.self"

# the same driver serving /dev/edu0
$C /proc/boot/edu-drv > /tmp/o4.srv 2>&1 &
waitfor $D 10
check o4-node-exists "[ -c $D ]"
check o4-live "ask 'live 7' | grep -q '^live ok'"
check o4-factorial-by-msi "ask 'fact 10' | grep -qx 'fact 3628800'"
check o4-factorial-5 "ask 'fact 5' | grep -qx 'fact 120'"
check o4-factorial-refuses-13 "ask 'fact 13' | grep -q '^error'"
check o4-dma-inside-the-window "ask 'dma 256' | grep -q '^dma ok len 256 blocked 0'"
check o4-dma-outside-blocked-and-reported "ask outside | grep -q '^outside blocked 1 untouched 1 addr '"
check o4-window-works-after-a-block "ask 'dma 128' | grep -q '^dma ok len 128 blocked 1'"
check o4-second-outside-block-counted "ask outside | grep -q '^outside blocked 1 untouched 1'"
check o4-bad-command-refused "ask bogus | grep -q '^error'"
check o4-overlong-command-refused "! echo 'live 1111111111111111111111111111111111111111111111111111' > $D"
check o4-other-user-cannot-use-it "! on -u 1000:1000 ksh -c 'echo \"live 1\" > $D'"
check o4-server-log-names-the-window "grep -q 'window: buffer A' /tmp/o4.srv && grep -q 'serving /dev/edu0' /tmp/o4.srv"
slay -f edu-drv >/dev/null 2>&1; sleep 1
check o4-node-gone-with-the-driver "[ ! -e $D ]"

# the confinement probe, under THIS manifest: own BAR yes; past the BAR, the IOMMU registers, another interrupt, I/O privilege no
$C /proc/boot/x2_confine_launch probe > /tmp/o4.probe 2>&1; r=$?
check o4-probe-passes-under-the-edu-manifest "[ $r -eq 0 ] && ! grep -q ': FAIL' /tmp/o4.probe"
# a manifest that cannot be loaded is refused before anything runs
/proc/boot/qcel-confine /proc/boot/none.manifest -- /proc/boot/edu-drv --selftest >/dev/null 2>&1; r=$?
check o4-refuses-a-bad-manifest "[ $r -eq 125 ]"

rm -f /tmp/o4.plan /tmp/o4.self /tmp/o4.err /tmp/o4.srv /tmp/o4.probe
echo "O4 result: $( [ $fails -eq 0 ] && echo PASS || echo FAIL ) ($fails failed)"
[ $fails -eq 0 ]
