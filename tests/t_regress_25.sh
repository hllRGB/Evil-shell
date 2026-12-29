#!/usr/bin/env bash
# Bash-compatible function names containing shell WORD characters.
.?(){ echo dotq; }
a?(){ echo aq; }
a*(){ echo astar; }
a!(){ echo abang; }
a](){ echo arb; }
a{(){ echo albr; }
a}(){ echo arbr; }
a,(){ echo acomma; }
a%(){ echo apct; }
a^(){ echo acaret; }
a~(){ echo atilde; }
a#(){ echo ahash; }
.?; a?; a*; a!; a]; a{; a}; a,; a%; a^; a~; a#

echo "Execution finish:t_regress_25.sh"
