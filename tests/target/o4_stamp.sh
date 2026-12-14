#!/bin/ksh
# The launcher's fail-closed stamp check on target, in an ordinary boot, for BOTH drivers: a stamp written from the live facts lets the
# driver start; a stamp that is missing, damaged, empty, or for other facts stops it with exit status 125 and the one message, and the driver
# never runs. Prints "STAMP <check>: PASS|FAIL".
fails=0
check() { name=$1; shift; if eval "$@" >/dev/null 2>&1; then echo "STAMP $name: PASS"; else echo "STAMP $name: FAIL"; fails=$((fails+1)); fi; }
C=/proc/boot/qcel-confine
D=/tmp/stamps   # the stamps' own directory: root's, closed to others (the launcher refuses a stamp in any other kind)
rm -rf $D; mkdir $D && chmod 755 $D

stamped() {   # SRC DST STAMPFILE: the manifest with a stamp line after its secpol_type
    sed "s|^\(secpol_type = .*\)\$|\1\nstamp = \"$3\"|" "$1" > "$2"
}
run_edu() { $C $D/st_edu.manifest -- /proc/boot/edu-drv --selftest > /tmp/st.out 2>&1; }
run_srv() { $C $D/st_srv.manifest -- /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest --selftest 200 > /tmp/st.out 2>&1; }

for d in edu srv; do
    src=/proc/boot/edu.manifest; run=run_edu; pass="grep -q '^EDU result: PASS' /tmp/st.out"
    [ $d = srv ] && { src=/proc/boot/x2_simnpu.manifest; run=run_srv; pass="grep -q '^SELFTEST PASS' /tmp/st.out"; }
    S=$D/st_$d.stamp
    stamped $src $D/st_$d.manifest $S
    check "$d-stamp-written-from-live-facts" "$C --write-stamp $src $S && [ -s $S ]"
    check "$d-starts-with-its-own-stamp" "$run && $pass"
    cp $S $D/st_$d.good
    # a stamp made for facts that do not hold (one digit of an interrupt moved) with the digest recomputed would be refused as a mismatch;
    # here the cheaper damage: a changed digit, a cut, empty, missing, extra text
    sed 's/^\(interrupt [0-9]*\) /\1 0/' $D/st_$d.good > $S
    $run; r=$?
    check "$d-edited-stamp-refused-and-driver-not-run" "[ $r -eq 125 ] && grep -q 'device facts changed since the policy was generated: regenerate it' /tmp/st.out && ! grep -q '^EDU \\|^SELFTEST' /tmp/st.out"
    head -c 90 $D/st_$d.good > $S; $run; r=$?
    check "$d-cut-stamp-refused" "[ $r -eq 125 ]"
    : > $S; $run; r=$?
    check "$d-empty-stamp-refused" "[ $r -eq 125 ]"
    rm -f $S; $run; r=$?
    check "$d-missing-stamp-refused" "[ $r -eq 125 ] && grep -q 'regenerate it' /tmp/st.out"
    { cat $D/st_$d.good; echo "ability io"; } > $S; $run; r=$?
    check "$d-text-after-the-digest-refused" "[ $r -eq 125 ]"
    cp $D/st_$d.good $S; chmod 666 $S; $run; r=$?
    check "$d-stamp-others-can-write-refused" "[ $r -eq 125 ] && grep -q 'not a root-owned file' /tmp/st.out"
    chmod 644 $S
    check "$d-starts-again-with-the-good-stamp" "$run && $pass"
    # a manifest that runs under a policy type but names no stamp is refused, not launched unchecked
    case $d in edu) nm=/proc/boot/edu.manifest;; srv) nm=/proc/boot/x2_simnpu.manifest;; esac
    if [ $d = edu ]; then $C $nm -- /proc/boot/edu-drv --selftest > /tmp/st.out 2>&1; else $C $nm -- /proc/boot/qcel-server --manifest $nm --selftest 200 > /tmp/st.out 2>&1; fi; r=$?
    check "$d-manifest-without-a-stamp-refused-and-driver-not-run" "[ $r -eq 125 ] && grep -q 'names no facts stamp' /tmp/st.out && ! grep -q '^EDU \\|^SELFTEST' /tmp/st.out"
    # the stamp's directory is part of the trust: others-writable, or a stamp reached through a link, is refused
    chmod 777 $D; $run; r=$?
    check "$d-stamp-in-a-directory-others-can-write-refused" "[ $r -eq 125 ] && grep -q 'directory' /tmp/st.out"
    chmod 755 $D
    mv $S $S.real; ln -s $S.real $S; $run; r=$?
    check "$d-stamp-reached-through-a-link-refused" "[ $r -eq 125 ]"
    rm -f $S; mv $S.real $S
    check "$d-starts-once-more-after-the-directory-is-closed-again" "$run && $pass"
    # writing: a link at the output path is replaced, never followed, and the new file is 0644 whatever the umask
    echo untouched > $D/victim; rm -f $D/w.stamp; ln -s $D/victim $D/w.stamp
    ( umask 077; $C --write-stamp $src $D/w.stamp )
    check "$d-write-does-not-follow-a-link-and-sets-0644" "[ \"\$(cat $D/victim)\" = untouched ] && [ ! -L $D/w.stamp ] && [ \"\$(ls -l $D/w.stamp | cut -c1-10)\" = -rw-r--r-- ]"
done
# a stamp from the other driver is refused
cp $D/st_edu.good $D/st_srv.stamp; run_srv; r=$?
check "the-other-drivers-stamp-refused" "[ $r -eq 125 ]"
# the shipped launcher has no way to write a stamp: the option is not there, nothing is written, and it says so with its usage status
/proc/boot/qcel-confine-prod --write-stamp /proc/boot/edu.manifest $D/prod.stamp >/dev/null 2>&1; r=$?
check "the-shipped-launcher-cannot-write-a-stamp" "[ $r -eq 2 ] && [ ! -e $D/prod.stamp ]"
rm -rf $D /tmp/st.out
echo "STAMP result: $( [ $fails -eq 0 ] && echo PASS || echo FAIL ) ($fails failed)"
[ $fails -eq 0 ]
