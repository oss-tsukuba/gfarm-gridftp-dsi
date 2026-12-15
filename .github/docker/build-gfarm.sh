#!/bin/sh
# build Gfarm of the commit $1 with GSI (the DSI uses the GSI functions of
# libgfarm), and install it into /usr/local
set -eux
mkdir /tmp/gfarm
cd /tmp/gfarm
git init -q
git fetch -q --depth 1 https://github.com/oss-tsukuba/gfarm.git "$1"
git checkout -q FETCH_HEAD
./configure -q --disable-check-python-mod --with-globus
make -s -j"$(nproc)"
make -s install
echo /usr/local/lib > /etc/ld.so.conf.d/gfarm.conf
ldconfig
cd /
rm -rf /tmp/gfarm
