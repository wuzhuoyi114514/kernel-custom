printf 'args=%s,%s,%s\n' "$#" "$1" "$2"
shift
printf '<%s>\n' "$@"
set -- one 'two words' ''
for arg; do printf 'arg=%s\n' "$arg"; done
value='two words'
printf '[%s]\n' "$value" $value '' escaped\ space
unset absent
echo "${absent:-default}"
false && echo wrong || echo fallback
! false && echo inverted
printf 'alpha beta gamma\n' > input
echo last >>input
read -r first rest <input
echo "$first:$rest"
cat <input | cat | cat
echo stderr 2>errors >&2
cat errors
touch sort-b sort-a
echo sort-? sort-[ab] 'sort-*'
if [ -d input ]; then
    echo wrong
elif test -f input && [ -s input ]; then
    echo file-ok
else
    echo wrong
fi
for item in red skip 'light blue' stop wrong; do
    if [ "$item" = skip ]; then continue; fi
    if [ "$item" = stop ]; then break; fi
    echo "color=$item"
done
index=0
while [ "$index" -lt 3 ]; do
    for sub in a b; do
        printf '%s%s\n' "$index" "$sub"
    done
    index=$((index + 1))
done
until [ "$index" -eq 1 ]; do index=$((index - 1)); done
echo "math=$(echo $((index + 2 * 3)))"
echo "sub=$(printf 'hello\n\n')!"
export sample=outer
sample=inner sh -c 'echo "$sample:$0:$1"' demo arg
echo "$sample"
echo 'echo from-stdin' | sh
sh -c 'exit 7'
echo "status=$?"
echo background >bg &
wait "$!"
cat bg
false &
failed=$!
true &
wait "$failed"
echo "wait=$?"
wait
describe() {
    for part in "$@"; do printf 'part=%s\n' "$part"; done
    if [ "$#" -gt 1 ]; then return 9; fi
    echo single
}
describe apple 'ice cream' > parts || echo "function=$?"
cat parts
echo "restored=$#:$1"
{ echo first; echo second; } >lines
while read -r line; do
    describe "$line" >> mirror
done < lines
cat mirror
for choice in a7 blue 'ice cream' z; do
    case "$choice" in
        'a*') echo wrong ;;
        a[0-9]|b*) echo "match=$choice" ;;
        'ice cream') echo literal ;;
        *) echo default ;;
    esac
done
(sample=subshell; echo "$sample"; exit 5) > isolated
echo "group=$?:$sample"
cat isolated
mkdir subdir
(cd subdir && cat ../isolated | cat)
test -f isolated && echo cwd-restored
value=$(false)
echo "substatus=$?"
echo 'multiple
lines'
echo ab\
cd
index=0
while [ "$index" -lt 18 ]; do
    true | cat
    index=$((index + 1))
done
echo shell-ok
