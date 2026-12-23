alias ex=exit ll='ls -l'
# adapted: alias listing order is implementation-defined (ours is insertion
# order), so sort before comparing
alias | grep -E 'ex=|ll=' | sort
echo status=$?
