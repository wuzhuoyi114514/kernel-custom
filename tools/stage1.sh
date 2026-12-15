# Run inside the guest on a disposable copy of the labelled ext2 disk.
[ "$EDITOR" = /usr/bin/edit ] || exit 1
[ "$TMPDIR" = /tmp ] || exit 2
grep -q /dev/sda /proc/mounts || exit 3
grep -q AKAOS /etc/fstab || exit 4
cd /root || exit 5
mkdir src dst src/inner || exit 6
printf 'Alpha\nbeta\nlast' > src/inner/a.txt
touch src/inner/a.txt empty || exit 7
[ -f empty ] && [ ! -s empty ] || exit 8
touch -c absent || exit 9
[ ! -e absent ] || exit 10
cp src/inner/a.txt ./src/inner/a.txt && exit 11
cp -r src src/inner/copy && exit 12
mv src src/inner/bad && exit 13
[ ! -e src/inner/copy ] && [ ! -e src/inner/bad ] || exit 14
rm -d src && exit 15
rm -r /tmp/.. && exit 16
rm /proc/version && exit 17
rm src/inner/a.txt/ && exit 17
cp /dev/zero infinite && exit 17
cp -r src dst || exit 18
[ "$(find dst -type f -name '*.txt')" = dst/src/inner/a.txt ] || exit 19
[ "$(grep -in alpha dst/src/inner/a.txt)" = '1:Alpha' ] || exit 20
[ "$(cat src/inner/a.txt | grep -v -c beta)" = 2 ] || exit 21
grep missing src/inner/a.txt
[ "$?" = 1 ] || exit 22
grep missing absent
[ "$?" = 2 ] || exit 23
mv dst/src/inner moved || exit 24
cd moved/.. && [ "$PWD" = /root ] || exit 25
echo obsolete > old
mv moved/a.txt old || exit 26
[ ! -e moved/a.txt ] && grep -q last old || exit 27
mv old dst || exit 28
cp dst/old empty || exit 29
grep -q beta empty || exit 30
rm -r src moved dst/src || exit 31
rm -f absent empty || exit 32
[ ! -e src ] && [ ! -e empty ] && [ ! -e moved ] || exit 33
cp /usr/local/bin/busybox large || exit 34
cp large disposable && rm disposable || exit 35
# A changed startup script and changed greeting must both survive reboot.
echo 'export STAGE=restored' >> /etc/profile
echo stage1-rebooted > /etc/motd
sync || exit 36
echo stage1-files-ok
