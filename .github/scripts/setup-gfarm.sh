#!/bin/sh
# set up a Gfarm file system of a single node in the private mode
# (gfmd with no metadata backend, and gfsd) for the user running this,
# with sharedsecret and GSI authentication.
# run setup-gsi.sh before this, with X509_CERT_DIR in the environment.
set -eux

prefix=$HOME/gfarm
user_dn=$(cat "$HOME/gsi/user_dn")

# -N: gfmd is started below with its certificate
config-gfarm -N -S -b none -a sharedsecret -a gsi -A "$(id -un)" \
	-D "$user_dn" --prefix "$prefix" -m 10601

# the host certificate of gfmd for GSI (gfsd uses the service
# certificate in /etc/grid-security/gfsd)
X509_USER_CERT=$HOME/gsi/hostcert.pem X509_USER_KEY=$HOME/gsi/hostkey.pem \
	"$prefix/etc/init.d/gfmd" start

config-gfsd -S --prefix "$prefix" -p 10600 -h localhost "$prefix/spool"

GFARM_CONFIG_FILE=$prefix/etc/gfarm2.conf
export GFARM_CONFIG_FILE
gfhost -lv
gfdf
gfuser -l
