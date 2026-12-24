#!/bin/zsh
# relinkkit.sh KIT OUT ORDER [SWAPS] : relink clang-23 from a kit made by kit.py, with ld64
# -order_file ORDER in place of any the kit's command has ("-": the command's own, if any; "none": no order) and a link map at OUT.map. SWAPS is a file of lines
# "INPUT REPLACEMENT": each link input named INPUT (as link.cmd names it) is replaced by
# REPLACEMENT, an archive or object of another kit, in the same place on the command line.
set -e
K=$1; O=$2; F=$3; X=$4
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
cd $K
python3 - "$K/link.cmd" "$O" "$F" "$X" > $O.cmd <<'PY'
import shlex,sys
words=shlex.split(open(sys.argv[1]).read()); out,order,swaps=sys.argv[2:5]
if order!='-': words=[w for w in words if not w.startswith('-Wl,-order_file,')]
i=words.index('-o'); words[i+1]=out
extra=['-Wl,-map,'+out+'.map']+(['-Wl,-order_file,'+order] if order not in ('-','none') else [])
words[i:i]=extra
if swaps:
    for line in open(swaps):
        a,b=line.split()
        if words.count(a)!=1: raise SystemExit('link input not named once: '+a)
        words[words.index(a)]=b
print(shlex.join(words))
PY
eval "$(cat $O.cmd)"
