#!/bin/sh
# set up a Gfarm file system of a single node in the private mode
# (gfmd with no metadata backend, and gfsd) for the user running this
set -eux

prefix=$HOME/gfarm

config-gfarm -S -b none -a sharedsecret -A "$(id -un)" --prefix "$prefix" \
	-m 10601
config-gfsd -S --prefix "$prefix" -p 10600 -h localhost "$prefix/spool"

GFARM_CONFIG_FILE=$prefix/etc/gfarm2.conf
export GFARM_CONFIG_FILE
gfhost -lv
gfdf
