s="alpha_beta_gamma"
n=0
for ((i=0; i<300000; i++)); do
  case "$s" in
    a*_gamma) n=$((n+1));;
    *_beta_*) n=$((n+2));;
    ?lpha*) n=$((n+3));;
    *) n=$((n-1));;
  esac
done
