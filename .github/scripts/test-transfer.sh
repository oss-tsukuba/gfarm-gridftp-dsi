#!/bin/sh
# tests of globus-gridftp-server with the Gfarm DSI, by anonymous access.
# the DSI accesses Gfarm by sharedsecret authentication.
set -eu

GFARM_CONFIG_FILE=$HOME/gfarm/etc/gfarm2.conf
export GFARM_CONFIG_FILE
port=2811
url=ftp://localhost:$port
dir=/dsi-test
tmp=$(mktemp -d)
log=$tmp/server.log
server_pid=

cleanup() {
	status=$?
	[ -n "$server_pid" ] && kill "$server_pid" 2>/dev/null || :
	if [ $status -ne 0 ]; then
		echo "=== globus-gridftp-server log ==="
		cat "$log" || :
	fi
	rm -rf "$tmp"
	exit $status
}
trap cleanup 0

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

pass() {
	echo "PASS: $*"
}

# FTP commands which globus-url-copy does not issue
ftp_quote() {
	q=
	for c; do
		q="$q -Q \"$c\""
	done
	eval curl -sS --user anonymous:dsi-test "\"$url/\"" "$q" -o /dev/null
}

# Gfarm for the DSI: sharedsecret authentication only
printf '%s\n' "auth disable gsi *" "auth disable gsi_auth *" \
	"include $GFARM_CONFIG_FILE" >"$tmp/gfarm2.conf"

GFARM_CONFIG_FILE=$tmp/gfarm2.conf \
	globus-gridftp-server -aa -anonymous-user "$(id -un)" -p $port \
	-control-interface 127.0.0.1 -dsi gfarm -debug \
	-log-level error,warn,info >"$log" 2>&1 &
server_pid=$!
i=0
until curl -s --user anonymous:dsi-test "$url/" -o /dev/null; do
	i=$((i + 1))
	[ $i -le 30 ] || fail "globus-gridftp-server does not start"
	sleep 1
done

gfrm -rf "$dir" 2>/dev/null || :

head -c 0 /dev/zero >"$tmp/empty"
echo hello >"$tmp/small"
head -c 20000000 /dev/urandom >"$tmp/large"

# upload, creating the directory
for f in empty small large; do
	globus-url-copy -cd "file://$tmp/$f" "$url$dir/$f" ||
		fail "upload $f"
	gfexport "$dir/$f" | cmp - "$tmp/$f" || fail "content of $f in Gfarm"
done
pass "upload"

# download
for f in empty small large; do
	globus-url-copy "$url$dir/$f" "file://$tmp/$f.down" ||
		fail "download $f"
	cmp "$tmp/$f.down" "$tmp/$f" || fail "content of downloaded $f"
done
pass "download"

# parallel streams
globus-url-copy -p 4 "file://$tmp/large" "$url$dir/large.p" ||
	fail "upload with parallel streams"
gfexport "$dir/large.p" | cmp - "$tmp/large" ||
	fail "content of the file uploaded with parallel streams"
globus-url-copy -p 4 "$url$dir/large.p" "file://$tmp/large.p.down" ||
	fail "download with parallel streams"
cmp "$tmp/large.p.down" "$tmp/large" ||
	fail "content of the file downloaded with parallel streams"
pass "parallel streams"

# overwrite
globus-url-copy "file://$tmp/small" "$url$dir/large.p" || fail "overwrite"
gfexport "$dir/large.p" | cmp - "$tmp/small" || fail "content after overwrite"
pass "overwrite"

# list
globus-url-copy -list "$url$dir/" >"$tmp/list" || fail "list"
for f in empty small large large.p; do
	grep -qx " *$f *" "$tmp/list" ||
		fail "$f is not listed: $(cat "$tmp/list")"
done
pass "list"

# size
[ "$(curl -sS --user anonymous:dsi-test -I "$url$dir/large" |
	sed -n 's/^Content-Length: *\([0-9]*\).*/\1/p')" = 20000000 ] ||
	fail "size"
pass "size"

# mkdir, rmdir, rename, chmod, delete
ftp_quote "MKD $dir/sub" || fail "MKD"
gftest -d "$dir/sub" || fail "the directory is not created"
ftp_quote "RMD $dir/sub" || fail "RMD"
gftest -e "$dir/sub" && fail "the directory is not removed"
ftp_quote "RNFR $dir/small" "RNTO $dir/renamed" || fail "rename"
gftest -f "$dir/renamed" || fail "the file is not renamed"
gftest -e "$dir/small" && fail "the old name remains"
ftp_quote "SITE CHMOD 600 $dir/renamed" || fail "SITE CHMOD"
[ "$(gfls -l "$dir/renamed" | cut -c 1-10)" = "-rw-------" ] ||
	fail "mode is not changed: $(gfls -l "$dir/renamed")"
ftp_quote "DELE $dir/renamed" || fail "DELE"
gftest -e "$dir/renamed" && fail "the file is not deleted"
pass "mkdir, rmdir, rename, chmod, delete"

# errors
globus-url-copy "$url$dir/no-such-file" "file://$tmp/x" 2>/dev/null &&
	fail "download of a missing file succeeds"
ftp_quote "RMD $dir" 2>/dev/null &&
	fail "RMD of a non-empty directory succeeds"
pass "errors"

echo "all tests passed"
