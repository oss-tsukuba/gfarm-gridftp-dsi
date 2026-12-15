#!/bin/sh
# set up a Gfarm file system of a single node with systemd, as root:
# gfmd with PostgreSQL, and gfsd, with sharedsecret and GSI
# authentication, and globus-gridftp-server with the DSI.
# users:
#	ci	the administrator of Gfarm, with the DN of the user
#		certificate; accesses Gfarm by GSI only (no shared key,
#		and sharedsecret is disabled in ~/.gfarm2rc)
#	anon	the user of anonymous access of GridFTP; accesses Gfarm by
#		sharedsecret
set -eux

gsiuser=ci
anonuser=anon
here=$(cd "$(dirname "$0")" && pwd)

for u in _gfarmmd _gfarmfs $gsiuser $anonuser; do
	id "$u" >/dev/null 2>&1 || useradd -m "$u"
done
# to check the authentication methods in the logs of gfmd and gfsd
usermod -a -G systemd-journal "$gsiuser"

sh "$here/setup-gsi.sh" "$gsiuser"
gsihome=$(getent passwd $gsiuser | cut -d: -f6)
user_dn=$(openssl x509 -noout -subject -nameopt compat \
	-in "$gsihome/.globus/usercert.pem" | sed 's/^subject=//')

echo "auth disable sharedsecret *" >"$gsihome/.gfarm2rc"
chown "$gsiuser" "$gsihome/.gfarm2rc"

config-gfarm -a sharedsecret -a gsi -A "$gsiuser" -D "$user_dn"
for u in _gfarmmd _gfarmfs $anonuser; do
	su "$u" -c "gfkey -f -p 31536000"
done
config-gfsd

su "$gsiuser" -c "grid-proxy-init -q -hours 2"
su "$gsiuser" -c "gfhost -c -a $(gfarm.arch.guess) -p 600 -n $(nproc) \
	$(hostname)"
systemctl start gfsd
su "$gsiuser" -c "gfuser -c $anonuser $anonuser / '' &&
	gfmkdir /tmp && gfchmod 1777 /tmp &&
	gfhost -lv && gfdf && gfuser -l"

# globus-gridftp-server (the systemd service of the package) with the DSI,
# and anonymous access mapped to $anonuser
mkdir -p /etc/gridftp.d
cat >/etc/gridftp.d/gfarm <<__EOF__
load_dsi_module gfarm
allow_anonymous 1
anonymous_user $anonuser
log_single /var/log/gridftp.log
log_level ERROR,WARN,INFO
__EOF__
systemctl restart globus-gridftp-server
systemctl is-active globus-gridftp-server
