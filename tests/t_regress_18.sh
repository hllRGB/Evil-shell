echo "== prefix append assigns from the old value =="
a=1
f() { echo "inside=[$a]"; }
a+=2 f
echo "after=[$a]"

echo "== prefix append keeps conversion attrs only for the value =="
declare -u u=foo
fu() { declare -p u; }
u+=bar fu
declare -p u

declare -i n=5
fn() { declare -p n; }
n+=2 fn
declare -p n

echo "== prefix append on an array uses element zero as scalar =="
arr=(1 2)
fa() { declare -p arr; }
arr+=x fa
declare -p arr

echo "== prefix append keeps multiple assignments left to right =="
a=1
fm() { echo "inside=[$a]"; }
a+=2 a+=3 fm

echo "== prefix assignment skips readonly variables =="
readonly ro=1
fr() { echo "inside=[$ro]"; }
ro=2 fr
ro+=2 fr
echo "after=[$ro]"

echo "== PATH append prefix keeps command lookup =="
export PATH=/usr/bin:/bin
fp() { command -v rm; echo "found=$?"; }
PATH+=":/nonexistent" fp
echo "after=[$PATH]"

echo "Execution finish:t_regress_18.sh"
