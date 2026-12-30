# Runs the real-DLL relief test on dump parts, all at once. Usage: rdll.sh <package> <dump prefix> <tag> <part>...
p=$1; d=$2; t=$3; shift 3
Z=$(cygpath -w "${FFXI_TEST_DDS:-/c/Program Files (x86)/PlayOnline/SquareEnix/PlayOnlineViewer/capture_20261109_185250/tex_3BED888550E3A1CC.dds}")  # any texture no list names
for i in "$@"; do a=$(ls "$d$i" | head -1); [ -n "$a" ] || { echo "no dumps in $d$i"; exit 1; }
powershell -NoProfile -ExecutionPolicy Bypass -File ../run_relieftest.ps1 -NoBuild -Relief "$(cygpath -w "$PWD/$p")" -Dumps "$(cygpath -w "$PWD/$d$i")" -MapA "$(cygpath -w "$PWD/$d$i/$a")" -MapZ "$Z" -Tag "$t$i" -Extend 0 > "/tmp/rt_$t$i.txt" 2>&1 & done; wait
