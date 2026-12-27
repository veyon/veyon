#!/usr/bin/env bash

set -e

BASEDIR=$(pwd)
BUILDDIR=/tmp/build-$1

$BASEDIR/.ci/common/strip-ultravnc-sources.sh

rm -rf $BUILDDIR
mkdir $BUILDDIR
cd $BUILDDIR

PREFIX=/usr/$1-w64-mingw32

# the libraries of the toolchain end up in the package: refuse those which look for configuration
# files or modules in directories users can create (override for test builds only)
if ! $BASEDIR/.ci/common/check-windows-library-paths.sh $PREFIX/bin ; then
	if [ -z "$VEYON_ALLOW_UNSAFE_LIBRARY_PATHS" ] ; then
		exit 1
	fi
	echo "WARNING: building with unsafe library paths, do not release this package" >&2
fi

$PREFIX/bin/qt-cmake $BASEDIR \
	-G Ninja \
	-DQT_TRANSLATIONS_DIR=$PREFIX/translations \
	-DWITH_BUNDLED_LIBVNC=ON \
	$CMAKE_FLAGS

if [ -z "$2" ] ; then
	ninja windows-binaries
else
	ninja ${@:2}
fi

mv veyon-*win* $BASEDIR

