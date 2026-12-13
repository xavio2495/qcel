#!/bin/ksh
# Usage: mkstamps.sh DIR NAME...  For each /proc/boot/NAME.manifest: DIR/NAME.manifest (the same manifest plus a stamp line) and
# DIR/NAME.stamp (written by the launcher from the device's live facts). DIR is made root's and closed to others, as the launcher requires.
d=$1; shift
rm -rf "$d"; mkdir "$d" && chmod 755 "$d" || exit 1
for n in "$@"; do
    sed "s|^\(secpol_type = .*\)\$|\1\nstamp = \"$d/$n.stamp\"|" /proc/boot/$n.manifest > "$d/$n.manifest" &&
        /proc/boot/qcel-confine --write-stamp /proc/boot/$n.manifest "$d/$n.stamp" || exit 1
done
