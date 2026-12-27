#!/usr/bin/env bash
#
# check-windows-library-paths.sh - refuse Windows libraries with unsafe compiled-in directories (for CI)
#
# Usage: .ci/common/check-windows-library-paths.sh <directory>...
#
# OpenSSL and Cyrus SASL look for their configuration file, provider/engine modules and plugins in
# directories compiled into the libraries. A POSIX-style path such as /usr/x86_64-w64-mingw32 is
# resolved against the current drive on Windows (C:\usr\x86_64-w64-mingw32), which any user can
# create below the root directory of the system drive. Veyon does not use these directories (see
# Veyon::Crypto::initializeLibrary() and LdapClient), but the libraries it ships must not offer them
# to other code either.
#
#   1. OPENSSLDIR, MODULESDIR and ENGINESDIR of every libcrypto-*.dll have to be absolute Windows
#      paths (drive letter), e.g. C:\Program Files\Common Files\SSL
#   2. no libsasl2-*.dll with a plugin directory starting with "/"
#
# All given directories are searched recursively. Exit status 1 if any rule is violated, 2 if no
# OpenSSL library has been found at all.

set -e

if [ $# -eq 0 ] ; then
	echo "Usage: $0 <directory>..." >&2
	exit 2
fi

status=0
checkedLibraries=0

fail()
{
	echo "ERROR: $*" >&2
	status=1
}

while IFS= read -r library ; do
	checkedLibraries=$((checkedLibraries + 1))
	for name in OPENSSLDIR MODULESDIR ENGINESDIR ; do
		# e.g. OPENSSLDIR: "C:\Program Files\Common Files\SSL"
		value=$(strings -a "$library" | sed -n -E "s/^$name: \"(.*)\"\$/\\1/p" | head -n 1)
		if [ -z "$value" ] ; then
			fail "$library: $name not found"
		elif ! echo "$value" | grep -q -E '^[A-Za-z]:[\\/]' ; then
			fail "$library: $name \"$value\" is not an absolute Windows path"
		fi
	done
done < <(find "$@" -type f -iname 'libcrypto-*.dll')

while IFS= read -r library ; do
	while IFS= read -r value ; do
		fail "$library: plugin directory \"$value\" is not an absolute Windows path"
	done < <(strings -a "$library" | grep -E '^/.*/sasl2(:|$)' || true)
done < <(find "$@" -type f -iname 'libsasl2-*.dll')

if [ $checkedLibraries -eq 0 ] ; then
	echo "ERROR: no libcrypto-*.dll found in $*" >&2
	exit 2
fi

if [ $status -eq 0 ] ; then
	echo "Windows library path checks passed ($checkedLibraries OpenSSL libraries)"
fi

exit $status
