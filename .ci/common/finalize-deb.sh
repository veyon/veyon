#!/usr/bin/env bash

set -e

cd $2

# show content
for i in *.deb ; do
	echo Contents of $i:
	dpkg -c $i
done

# the helper for blocking input devices must be setuid root
for i in *.deb ; do
	if ! dpkg -c $i | grep -Eq '^-rwsr-xr-x root/root .*/veyon-input-helper$' ; then
		echo "$i: veyon-input-helper is not setuid root"
		exit 1
	fi
done

# show package information and dependencies
for i in *.deb ; do
	echo Package information for $i:
	dpkg -I $i
done

# move to Docker volume
mv -v *.deb $1
