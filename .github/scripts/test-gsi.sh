#!/bin/sh
# tests of globus-gridftp-server with the Gfarm DSI, by GSI authentication.
# the DSI accesses Gfarm by GSI authentication with the credential
# delegated by the client, since sharedsecret authentication is disabled
# for it.  run setup-gsi.sh and setup-gfarm.sh before this, with
# X509_CERT_DIR=$HOME/gsi/certificates in the environment.
set -eu

port=2812
url=gsiftp://$(hostname):$port
dir=/dsi-gsi-test
user_dn=$(cat "$HOME/gsi/user_dn")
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

# Gfarm for the DSI: GSI authentication only
printf '%s\n' "auth disable sharedsecret *" \
	"include $HOME/gfarm/etc/gfarm2.conf" >"$tmp/gfarm2.conf"

# the server uses the host certificate, and maps the user by grid-mapfile
X509_USER_CERT=$HOME/gsi/hostcert.pem X509_USER_KEY=$HOME/gsi/hostkey.pem \
	GRIDMAP=$HOME/gsi/grid-mapfile GFARM_CONFIG_FILE=$tmp/gfarm2.conf \
	globus-gridftp-server -p $port -dsi gfarm -debug \
	-log-level error,warn,info >"$log" 2>&1 &
server_pid=$!

GFARM_CONFIG_FILE=$HOME/gfarm/etc/gfarm2.conf
export GFARM_CONFIG_FILE
grid-proxy-init -q -hours 1 || fail "grid-proxy-init"

i=0
until globus-url-copy -list "$url/" >/dev/null 2>&1; do
	i=$((i + 1))
	[ $i -le 30 ] || fail "globus-gridftp-server does not start"
	sleep 1
done
grep -q "gfarm_gsi_client_cred_name: $user_dn" "$log" ||
	fail "the DSI does not use the delegated credential"
pass "the DSI uses the delegated credential of $user_dn"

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

# a DN which is not in grid-mapfile (the service certificate of gfsd)
X509_USER_PROXY= X509_USER_CERT=/etc/grid-security/gfsd/gfsdcert.pem \
	X509_USER_KEY=/etc/grid-security/gfsd/gfsdkey.pem \
	globus-url-copy "$url$dir/small" "file://$tmp/x" >"$tmp/err" 2>&1 &&
	fail "access by a DN not in grid-mapfile"
grep -qi "gridmap\|authoriz\|530" "$tmp/err" ||
	fail "unexpected error: $(cat "$tmp/err")"
pass "access by a DN not in grid-mapfile is refused"

gfrm -rf "$dir"
echo "all tests passed"
