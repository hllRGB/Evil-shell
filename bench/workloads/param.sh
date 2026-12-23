v="prefix_abc_suffix_abc"
for ((i=0; i<200000; i++)); do
  a=${v#prefix_}
  b=${v%suffix_abc}
  c=${v/abc/XYZ}
  d=${v:7:3}
  e=${#v}
  f=${v:-default}
done
