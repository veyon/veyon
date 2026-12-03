#!/bin/sh
# build-pkg.sh - build the macOS installer package
#
# SPDX-FileCopyrightText: 2026 Veyon Community
# SPDX-License-Identifier: GPL-2.0-or-later
#
# usage: build-pkg.sh <cmake> <build directory> <macos source directory> <version> <architectures>
#                     <code signing identity> <installer signing identity> <output file>
#
# Run by the "macos-pkg" target. Installs the build into a staging directory (which completes and signs the
# application bundles, see deploy-bundles.sh) and wraps the result into a product archive which installs
# to /Applications/Veyon and /Library/Application Support/Veyon. The package is signed if an installer signing identity is given.

set -eu

CMAKE="$1"
BUILD_DIR="$2"
SOURCE_DIR="$3"
VERSION="$4"
ARCHITECTURES="$5"
CODESIGN_IDENTITY="$6"
INSTALLER_IDENTITY="$7"
OUTPUT="$8"

WORK_DIR="$(/usr/bin/mktemp -d "$BUILD_DIR/macos-pkg.XXXXXX")"
trap '/bin/rm -rf "$WORK_DIR"' EXIT

DESTDIR="$WORK_DIR/root" "$CMAKE" --install "$BUILD_DIR" --prefix / > "$WORK_DIR/install.log" 2>&1 || {
	/usr/bin/tail -n 20 "$WORK_DIR/install.log" >&2
	exit 1
}

# application bundles are always installed to their fixed locations (instead of over copies found elsewhere) and
# always replaced by the version of this package
/usr/bin/pkgbuild --analyze --root "$WORK_DIR/root" "$WORK_DIR/components.plist" > /dev/null
INDEX=0
while /usr/libexec/PlistBuddy -c "Print :$INDEX:RootRelativeBundlePath" "$WORK_DIR/components.plist" > /dev/null 2>&1; do
	for KEY in BundleIsRelocatable BundleIsVersionChecked; do
		/usr/libexec/PlistBuddy -c "Delete :$INDEX:$KEY" "$WORK_DIR/components.plist" 2> /dev/null || true
		/usr/libexec/PlistBuddy -c "Add :$INDEX:$KEY bool false" "$WORK_DIR/components.plist"
	done
	INDEX=$((INDEX + 1))
done
[ "$INDEX" -gt 0 ] || { echo "build-pkg.sh: no application bundles found" >&2; exit 1; }

/usr/bin/pkgbuild \
	--root "$WORK_DIR/root" \
	--component-plist "$WORK_DIR/components.plist" \
	--identifier io.veyon.veyon \
	--version "$VERSION" \
	--install-location / \
	--scripts "$SOURCE_DIR/pkg-scripts" \
	"$WORK_DIR/veyon.pkg"

/usr/bin/productbuild --synthesize --package "$WORK_DIR/veyon.pkg" "$WORK_DIR/distribution.xml"
/usr/bin/sed -i '' -e "s|<installer-gui-script\\(.*\\)>|<installer-gui-script\\1><title>Veyon $VERSION</title><license file=\"COPYING\"/>|" \
	-e "s|hostArchitectures=\"[^\"]*\"|hostArchitectures=\"$ARCHITECTURES\"|" \
	"$WORK_DIR/distribution.xml"
# productbuild does not document what it writes: never continue with a distribution the replacements above
# did not apply to, the package would silently lack the title and license or run on other architectures
for EXPECTED in "<title>Veyon $VERSION</title>" "hostArchitectures=\"$ARCHITECTURES\""; do
	/usr/bin/grep -q -F -e "$EXPECTED" "$WORK_DIR/distribution.xml" || {
		echo "build-pkg.sh: unexpected distribution written by productbuild, could not set $EXPECTED" >&2
		exit 1
	}
done
/bin/mkdir "$WORK_DIR/resources"
/bin/cp "$SOURCE_DIR/../COPYING" "$WORK_DIR/resources/"

/bin/rm -f "$OUTPUT"
if [ -n "$INSTALLER_IDENTITY" ]; then
	/usr/bin/productbuild --distribution "$WORK_DIR/distribution.xml" --package-path "$WORK_DIR" \
		--resources "$WORK_DIR/resources" --sign "$INSTALLER_IDENTITY" --timestamp "$OUTPUT"
else
	/usr/bin/productbuild --distribution "$WORK_DIR/distribution.xml" --package-path "$WORK_DIR" \
		--resources "$WORK_DIR/resources" "$OUTPUT"
fi

echo "Created $OUTPUT"

if [ "$CODESIGN_IDENTITY" = "-" ] || [ -z "$INSTALLER_IDENTITY" ]; then
	echo "WARNING: this package is NOT suitable for distribution:" >&2
	if [ "$CODESIGN_IDENTITY" = "-" ]; then
		echo "WARNING:  - the applications (including the service running as root) are signed ad-hoc and" >&2
		echo "WARNING:    therefore run with library validation disabled (VEYON_MACOS_CODESIGN_IDENTITY)" >&2
	fi
	if [ -z "$INSTALLER_IDENTITY" ]; then
		echo "WARNING:  - the package is not signed (VEYON_MACOS_INSTALLER_IDENTITY)" >&2
	fi
fi
