#!/bin/sh
# create a CA, a host certificate (host/HOSTNAME) for gfmd and
# globus-gridftp-server, a service certificate (gfsd/HOSTNAME) for gfsd,
# and a user certificate of $1, in the standard locations, as root.
# another user certificate, which is not in grid-mapfile, is created in
# ~$1/.globus/other for a test.
# grid-mapfile is for globus-gridftp-server only; Gfarm maps the DN to
# the user by the DN registered by gfuser.
set -eux
umask 022

user=$1
gs=/etc/grid-security
ca_dn="/O=Grid/OU=Gfarm DSI test/CN=Test CA"
user_dn="/O=Grid/OU=Gfarm DSI test/CN=$user"
host=$(hostname)
work=$(mktemp -d)
cd "$work"

mkdir -p "$gs/certificates" "$gs/gfsd"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "$ca_dn" \
	-addext basicConstraints=critical,CA:true \
	-addext keyUsage=critical,keyCertSign,cRLSign \
	-keyout ca.key -out ca.pem
hash=$(openssl x509 -noout -hash -in ca.pem)
cp ca.pem "$gs/certificates/$hash.0"
cat >"$gs/certificates/$hash.signing_policy" <<__EOF__
access_id_CA X509 '$ca_dn'
pos_rights globus CA:sign
cond_subjects globus '"/O=Grid/OU=Gfarm DSI test/*"'
__EOF__

# issue DN KEY CERT OWNER
issue() {
	openssl req -newkey rsa:2048 -nodes -subj "$1" -keyout "$2" -out req.csr
	printf '%s\n' basicConstraints=CA:false \
		keyUsage=critical,digitalSignature,keyEncipherment >ext.cnf
	openssl x509 -req -in req.csr -CA ca.pem -CAkey ca.key \
		-CAcreateserial -days 2 -extfile ext.cnf -out "$3"
	chmod 644 "$3"
	chmod 400 "$2"
	chown "$4" "$2" "$3"
}

# "/" in CN is escaped for openssl
issue "/O=Grid/OU=Gfarm DSI test/CN=host\\/$host" \
	"$gs/hostkey.pem" "$gs/hostcert.pem" root
issue "/O=Grid/OU=Gfarm DSI test/CN=gfsd\\/$host" \
	"$gs/gfsd/gfsdkey.pem" "$gs/gfsd/gfsdcert.pem" _gfarmfs
home=$(getent passwd "$user" | cut -d: -f6)
mkdir -p "$home/.globus"
issue "$user_dn" "$home/.globus/userkey.pem" "$home/.globus/usercert.pem" \
	"$user"
mkdir -p "$home/.globus/other"
issue "/O=Grid/OU=Gfarm DSI test/CN=other" "$home/.globus/other/userkey.pem" \
	"$home/.globus/other/usercert.pem" "$user"
chown "$user" "$home/.globus" "$home/.globus/other"

echo "\"$user_dn\" $user" >"$gs/grid-mapfile"
cd /
rm -rf "$work"
