#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Downloads and prepares everything build-windows.sh needs to build the screen recorder plugin
# for an official Windows (64 bit) release of Veyon:
#
#   - the files of the official Veyon installer (the plugin is linked against its DLLs)
#   - the Veyon source code of the same version (headers)
#   - Qt headers and the Qt host tools (moc, rcc) of the Qt version used by that Veyon release
#   - the QCA headers
#
# Usage:   tools/prepare-windows-sdk.sh [Veyon version] [SDK directory]
# Example: tools/prepare-windows-sdk.sh 4.11.7 sdk
#
# Tested on Ubuntu 24.04 (also inside WSL) with these packages installed:
#   git ca-certificates curl cmake ninja-build g++ g++-mingw-w64-x86-64-posix 7zip
#
# This needs about 1 GB of disk space and about 10 minutes (the Qt host tools are compiled).
# Nothing is installed outside of the SDK directory.

set -euo pipefail

VEYON_VERSION="${1:-4.11.7}"
SDK_DIR="${2:-sdk}"
JOBS="${JOBS:-$(nproc)}"

mkdir -p "$SDK_DIR"
SDK_DIR="$(cd "$SDK_DIR" && pwd)"

need() {
	command -v "$1" > /dev/null || { echo "Required program \"$1\" not found (package $2)" >&2; exit 1; }
}
need git git
need curl curl
need cmake cmake
need ninja ninja-build
need g++ g++
need strings binutils
need x86_64-w64-mingw32-g++-posix g++-mingw-w64-x86-64-posix
SEVEN_ZIP="$(command -v 7z || command -v 7zz || true)"
[ -n "$SEVEN_ZIP" ] || { echo 'Required program "7z" or "7zz" not found (package 7zip)' >&2; exit 1; }

step() { echo; echo "=== $* ==="; }

# --- official Veyon installer ---------------------------------------------------------------
INSTALLER="veyon-$VEYON_VERSION.0-win64-setup.exe"
if [ ! -f "$SDK_DIR/veyon-win/veyon-core.dll" ]; then
	step "Downloading and unpacking $INSTALLER"
	for attempt in 1 2 3 4 5; do
		if curl -fsSL -o "$SDK_DIR/$INSTALLER" \
			"https://github.com/veyon/veyon/releases/download/v$VEYON_VERSION/$INSTALLER"; then
			break
		fi
		[ "$attempt" -lt 5 ] || { echo "Download failed" >&2; exit 1; }
		sleep $((attempt * 4))
	done
	rm -rf "$SDK_DIR/veyon-win"
	mkdir -p "$SDK_DIR/veyon-win"
	"$SEVEN_ZIP" x -y -o"$SDK_DIR/veyon-win" "$SDK_DIR/$INSTALLER" > "$SDK_DIR/unpack.log"
	[ -f "$SDK_DIR/veyon-win/veyon-core.dll" ] || { echo "veyon-core.dll not found in installer" >&2; exit 1; }
fi

# the version numbers are embedded in the libraries (awk reads all of its input, so the pipe is
# never closed early)
first_match() { strings -a "$1" | awk -v pattern="$2" '$0 ~ pattern && !found { print; found = 1 }'; }
QT_VERSION="${QT_VERSION:-$(first_match "$SDK_DIR/veyon-win/Qt6Core.dll" '^6[.][0-9]+[.][0-9]+$')}"
QCA_VERSION="${QCA_VERSION:-$(first_match "$SDK_DIR/veyon-win/libqca-qt6.dll" '^2[.][0-9]+[.][0-9]+$')}"
[ -n "$QT_VERSION" ] || { echo "Could not determine the Qt version, please set QT_VERSION" >&2; exit 1; }
[ -n "$QCA_VERSION" ] || { echo "Could not determine the QCA version, please set QCA_VERSION" >&2; exit 1; }
echo "Veyon $VEYON_VERSION for Windows uses Qt $QT_VERSION and QCA $QCA_VERSION"

# --- Veyon source code ----------------------------------------------------------------------
if [ ! -f "$SDK_DIR/veyon-src/core/src/VeyonCore.h" ]; then
	step "Fetching the Veyon $VEYON_VERSION source code"
	rm -rf "$SDK_DIR/veyon-src"
	git -c advice.detachedHead=false clone -q --depth 1 -b "v$VEYON_VERSION" https://github.com/veyon/veyon.git "$SDK_DIR/veyon-src"
fi

# --- Qt: host tools and headers for the target ----------------------------------------------
QT_DIR="$SDK_DIR/qt-$QT_VERSION"
mkdir -p "$QT_DIR"

if [ ! -f "$QT_DIR/qtbase/CMakeLists.txt" ]; then
	step "Fetching the Qt $QT_VERSION source code (qtbase)"
	rm -rf "$QT_DIR/qtbase"
	git -c advice.detachedHead=false clone -q --depth 1 -b "v$QT_VERSION" https://github.com/qt/qtbase.git "$QT_DIR/qtbase"
fi

if [ ! -x "$QT_DIR/host/libexec/moc" ] || [ ! -x "$QT_DIR/host/libexec/rcc" ]; then
	step "Building the Qt host tools (this takes a while)"
	rm -rf "$QT_DIR/host"
	mkdir -p "$QT_DIR/host"
	(
		cd "$QT_DIR/host"
		cmake ../qtbase -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD" \
			-DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF \
			-DINPUT_opengl=no -DFEATURE_opengl=OFF -DFEATURE_dbus=OFF -DFEATURE_icu=OFF -DFEATURE_openssl=OFF \
			-DFEATURE_sql=OFF -DFEATURE_testlib=OFF -DFEATURE_printsupport=OFF -DFEATURE_xcb=OFF \
			-DFEATURE_glib=OFF -DFEATURE_zstd=OFF -DFEATURE_system_zlib=OFF > configure.log 2>&1 ||
			{ tail -30 configure.log >&2; exit 1; }
		ninja -j "$JOBS" host_tools > build.log 2>&1 || { tail -30 build.log >&2; exit 1; }
	)
fi

if [ ! -f "$QT_DIR/mingw-toolchain.cmake" ]; then
	cat > "$QT_DIR/mingw-toolchain.cmake" <<-EOF
		set(CMAKE_SYSTEM_NAME Windows)
		set(CMAKE_SYSTEM_PROCESSOR x86_64)
		set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc-posix)
		set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++-posix)
		set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
		set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
		set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
		set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
		set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
		set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
	EOF
fi

if [ ! -f "$QT_DIR/target/include/QtWidgets/qwidget.h" ]; then
	step "Generating the Qt headers for Windows"
	rm -rf "$QT_DIR/target"
	mkdir -p "$QT_DIR/target"
	(
		cd "$QT_DIR/target"
		# Qt itself is not built for Windows - configuring it is enough to generate the headers
		cmake ../qtbase -G Ninja -DCMAKE_TOOLCHAIN_FILE="$QT_DIR/mingw-toolchain.cmake" \
			-DQT_HOST_PATH="$QT_DIR/host" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD" \
			-DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF \
			-DFEATURE_dbus=OFF -DFEATURE_openssl=OFF -DFEATURE_schannel=ON -DFEATURE_sql=OFF \
			-DFEATURE_icu=OFF -DFEATURE_zstd=OFF > configure.log 2>&1 ||
			{ tail -30 configure.log >&2; exit 1; }
		ninja -j "$JOBS" sync_all_public_headers > sync.log 2>&1 || { tail -30 sync.log >&2; exit 1; }
	)
	[ -f "$QT_DIR/target/include/QtWidgets/qwidget.h" ] || { echo "Qt headers have not been generated" >&2; exit 1; }
fi

# --- QCA headers ----------------------------------------------------------------------------
QCA_DIR="$SDK_DIR/qca-$QCA_VERSION"
if [ ! -f "$QCA_DIR/include/QtCrypto/qca_export.h" ]; then
	step "Fetching the QCA $QCA_VERSION headers"
	rm -rf "$QCA_DIR"
	mkdir -p "$QCA_DIR/include/QtCrypto"
	git -c advice.detachedHead=false clone -q --depth 1 -b "v$QCA_VERSION" https://github.com/KDE/qca.git "$QCA_DIR/src"
	cp "$QCA_DIR"/src/include/QtCrypto/*.h "$QCA_DIR/src/include/QtCrypto/QtCrypto" "$QCA_DIR/include/QtCrypto/"
	IFS=. read -r qca_major qca_minor qca_patch <<< "$QCA_VERSION"
	sed -e "s/@QCA_LIB_MAJOR_VERSION@/$qca_major/" -e "s/@QCA_LIB_MINOR_VERSION@/$qca_minor/" \
		-e "s/@QCA_LIB_PATCH_VERSION@/$qca_patch/" -e "s/@QCA_LIB_VERSION_STRING@/$QCA_VERSION/" \
		"$QCA_DIR/src/include/QtCrypto/qca_version.h.in" > "$QCA_DIR/include/QtCrypto/qca_version.h"
	# normally generated by the build system of QCA
	cat > "$QCA_DIR/include/QtCrypto/qca_export.h" <<-EOF
		#ifndef QCA_EXPORT_H
		#define QCA_EXPORT_H

		/* QCA is used as a shared library (libqca-qt6.dll) */
		#include <QtCore/qglobal.h>

		#ifndef QCA_EXPORT
		#  define QCA_EXPORT Q_DECL_IMPORT
		#endif
		#ifndef QCA_NO_EXPORT
		#  define QCA_NO_EXPORT
		#endif
		#ifndef QCA_DEPRECATED
		#  define QCA_DEPRECATED __attribute__ ((__deprecated__))
		#endif
		#ifndef QCA_DEPRECATED_EXPORT
		#  define QCA_DEPRECATED_EXPORT QCA_EXPORT QCA_DEPRECATED
		#endif
		#ifndef QCA_DEPRECATED_NO_EXPORT
		#  define QCA_DEPRECATED_NO_EXPORT QCA_NO_EXPORT QCA_DEPRECATED
		#endif

		#endif /* QCA_EXPORT_H */
	EOF
fi

# --- settings for build-windows.sh ----------------------------------------------------------
cat > "$SDK_DIR/env.sh" <<EOF
# generated by tools/prepare-windows-sdk.sh for Veyon $VEYON_VERSION
export VEYON_SRC="$SDK_DIR/veyon-src"
export VEYON_WIN="$SDK_DIR/veyon-win"
export VEYON_VERSION="$VEYON_VERSION"
export QT_HEADERS="$QT_DIR/target/include"
export QT_MKSPEC="$QT_DIR/qtbase/mkspecs/win32-g++"
export QT_HOST_TOOLS="$QT_DIR/host/libexec"
export QCA_HEADERS="$QCA_DIR/include"
export MINGW_TOOLCHAIN_FILE="$QT_DIR/mingw-toolchain.cmake"
EOF

step "Done"
echo "Settings have been written to $SDK_DIR/env.sh - now run:"
echo
echo "    SDK_ENV=\"$SDK_DIR/env.sh\" ./build-windows.sh"
