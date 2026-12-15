#!/bin/sh
# tests of globus-gridftp-server with the Gfarm DSI by GSI authentication,
# run as the user of the user certificate (setup-gfarm.sh).  the user has
# no shared key, and sharedsecret is disabled, thus the DSI accesses Gfarm
# by GSI authentication with the credential delegated by the client.
set -eu

url=gsiftp://$(hostname):2811
dir=/tmp/dsi-gsi-test
user_dn=$(grid-proxy-info -identity 2>/dev/null ||
	openssl x509 -noout -subject -nameopt compat \
	-in "$HOME/.globus/usercert.pem" | sed 's/^subject=//')
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' 0

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

pass() {
	echo "PASS: $*"
}

grid-proxy-init -q -hours 1 || fail "grid-proxy-init"
since=$(date '+%Y-%m-%d %H:%M:%S')
gfrm -rf "$dir" 2>/dev/null || :

echo hello >"$tmp/small"
head -c 20000000 /dev/urandom >"$tmp/large"

for f in small large; do
	globus-url-copy -cd "file://$tmp/$f" "$url$dir/$f" ||
		fail "upload $f"
	gfexport "$dir/$f" | cmp - "$tmp/$f" || fail "content of $f in Gfarm"
	[ "$(gfls -l "$dir/$f" | awk '{ print $3 }')" = "$(id -un)" ] ||
		fail "owner of $f: $(gfls -l "$dir/$f")"
done
pass "upload"

for f in small large; do
	globus-url-copy "$url$dir/$f" "file://$tmp/$f.down" ||
		fail "download $f"
	cmp "$tmp/$f.down" "$tmp/$f" || fail "content of downloaded $f"
done
pass "download"

globus-url-copy -p 4 "file://$tmp/large" "$url$dir/large.p" ||
	fail "upload with parallel streams"
gfexport "$dir/large.p" | cmp - "$tmp/large" ||
	fail "content of the file uploaded with parallel streams"
globus-url-copy -p 4 "$url$dir/large.p" "file://$tmp/large.p.down" ||
	fail "download with parallel streams"
cmp "$tmp/large.p.down" "$tmp/large" ||
	fail "content of the file downloaded with parallel streams"
pass "parallel streams"

globus-url-copy -list "$url$dir/" >"$tmp/list" || fail "list"
for f in small large large.p; do
	grep -qx " *$f *" "$tmp/list" ||
		fail "$f is not listed: $(cat "$tmp/list")"
done
pass "list"

# the DSI used the delegated credential, and gfmd and gfsd authenticated
# the user only by GSI
grep -q "gfarm_gsi_client_cred_name: $user_dn" /var/log/gridftp.log ||
	fail "the DSI does not use the delegated credential"
journalctl --no-pager -q -t gfmd -t gfsd --since "$since" >"$tmp/journal"
grep -q "($(id -un)@[^)]*) authenticated: auth=gsi " "$tmp/journal" ||
	fail "no GSI authentication of $(id -un) in gfmd and gfsd"
grep "($(id -un)@[^)]*) authenticated: auth=sharedsecret" "$tmp/journal" &&
	fail "sharedsecret authentication of $(id -un)"
pass "the DSI uses GSI authentication with the delegated credential"

# a DN which is not in grid-mapfile
X509_USER_PROXY= X509_USER_CERT=$HOME/.globus/other/usercert.pem \
	X509_USER_KEY=$HOME/.globus/other/userkey.pem \
	globus-url-copy "$url$dir/small" "file://$tmp/x" >"$tmp/err" 2>&1 &&
	fail "access by a DN not in grid-mapfile"
grep -qi "gridmap\|authoriz\|530" "$tmp/err" ||
	fail "unexpected error: $(cat "$tmp/err")"
pass "access by a DN not in grid-mapfile is refused"

gfrm -rf "$dir"
echo "all tests passed"
