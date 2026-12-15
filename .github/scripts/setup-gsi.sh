#!/bin/sh
# create a CA, a host certificate for gfmd (host/HOSTNAME), a service
# certificate for gfsd (gfsd/localhost), and a user certificate, for GSI
# authentication.  gfmd and gfsd run as the user running this in the
# private mode.  gfmd uses X509_USER_CERT and X509_USER_KEY given by
# setup-gfarm.sh, and gfsd uses /etc/grid-security/gfsd/gfsd{cert,key}.pem
# set by its rc script, thus /etc/grid-security/gfsd should be writable
# by the user.  the environment of the tests should have
# X509_CERT_DIR=$HOME/gsi/certificates.
# grid-mapfile is for globus-gridftp-server only; Gfarm maps the DN to
# the user by the DN registered by gfuser (config-gfarm -D).
set -eux
umask 022

dir=$HOME/gsi
ca_dn="/O=Grid/OU=Gfarm DSI test/CN=Test CA"
user_dn="/O=Grid/OU=Gfarm DSI test/CN=$(id -un)"

mkdir -p "$dir/certificates" "$HOME/.globus"
cd "$dir"

openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "$ca_dn" \
	-addext basicConstraints=critical,CA:true \
	-addext keyUsage=critical,keyCertSign,cRLSign \
	-keyout ca.key -out ca.pem
hash=$(openssl x509 -noout -hash -in ca.pem)
cp ca.pem "certificates/$hash.0"
cat >"certificates/$hash.signing_policy" <<__EOF__
access_id_CA X509 '$ca_dn'
pos_rights globus CA:sign
cond_subjects globus '"/O=Grid/OU=Gfarm DSI test/*"'
__EOF__

# issue DN KEY CERT
issue() {
	openssl req -newkey rsa:2048 -nodes -subj "$1" -keyout "$2" -out req.csr
	printf '%s\n' basicConstraints=CA:false \
		keyUsage=critical,digitalSignature,keyEncipherment >ext.cnf
	openssl x509 -req -in req.csr -CA ca.pem -CAkey ca.key \
		-CAcreateserial -days 2 -extfile ext.cnf -out "$3"
	chmod 644 "$3"
	chmod 400 "$2"
	rm -f req.csr ext.cnf
}

# "/" in CN is escaped for openssl
issue "/O=Grid/OU=Gfarm DSI test/CN=host\\/$(hostname)" hostkey.pem hostcert.pem
issue "/O=Grid/OU=Gfarm DSI test/CN=gfsd\\/localhost" \
	/etc/grid-security/gfsd/gfsdkey.pem /etc/grid-security/gfsd/gfsdcert.pem
issue "$user_dn" "$HOME/.globus/userkey.pem" "$HOME/.globus/usercert.pem"

echo "\"$user_dn\" $(id -un)" >grid-mapfile
echo "$user_dn" >user_dn
