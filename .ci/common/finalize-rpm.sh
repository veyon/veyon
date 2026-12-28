#!/usr/bin/env bash

set -e

cd $2

# show files
for i in *.rpm ; do
	echo Contents of $i:
	rpm -qlp $i
done

# the helper for blocking input devices must be setuid root
for i in *.rpm ; do
	if ! rpm -qlvp $i | grep -Eq '^-rwsr-xr-x +[0-9]+ +root +root .*/veyon-input-helper$' ; then
		echo "$i: veyon-input-helper is not setuid root"
		exit 1
	fi
done

# show dependencies
for i in *.rpm ; do
	echo Package information for $i:
	rpm -qpR $i
done

# move to Docker volume
mv -v *.rpm $1
