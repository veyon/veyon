#!/bin/sh
# deploy-bundles.sh - make the installed Veyon application bundles self-contained and sign them
#
# SPDX-FileCopyrightText: 2026 Veyon Community
# SPDX-License-Identifier: GPL-2.0-or-later
#
# usage: deploy-bundles.sh <bundle directory> <macdeployqt> <Qt library directory> <Qt plugin directory>
#                          <QCA OpenSSL plugin> <OpenSSL legacy provider or ""> <Qt translations directory>
#                          <code signing identity> <entitlements file>
#
# Run by "cmake --install" after all files have been installed. For every application bundle it
#  - copies the Qt frameworks and plugins, the QCA OpenSSL plugin and all other non-system libraries
#    into the bundle and rewrites the library references accordingly,
#  - refuses to continue if a reference to a library outside of the bundle and the system is left,
#  - signs all code from the inside out with the hardened runtime enabled.

set -eu

BUNDLE_DIR="$1"
MACDEPLOYQT="$2"
QT_LIB_DIR="$3"
QT_PLUGIN_DIR="$4"
QCA_OSSL_PLUGIN="$5"
OPENSSL_LEGACY_PROVIDER="$6"
QT_TRANSLATIONS_DIR="$7"
IDENTITY="$8"
ENTITLEMENTS="$9"

fail()
{
	echo "deploy-bundles.sh: $*" >&2
	exit 1
}

is_macho()
{
	case "$(/usr/bin/file -b "$1")" in
		Mach-O*) return 0 ;;
	esac
	return 1
}

# signs the given code and shows the output of codesign only if it fails
sign()
{
	if [ "$IDENTITY" = "-" ]; then
		set -- --sign - "$@"
	else
		set -- --sign "$IDENTITY" --timestamp "$@"
	fi

	SIGN_OUTPUT="$(/usr/bin/codesign --force --options runtime "$@" 2>&1)" || fail "codesign $* failed: $SIGN_OUTPUT"
}

for APP in "$BUNDLE_DIR"/*.app; do
	[ -d "$APP" ] || fail "no application bundles in $BUNDLE_DIR"

	NAME="$(basename "$APP" .app)"
	CONTENTS="$APP/Contents"
	echo "-- Completing $NAME.app"

	# start over with everything a previous run has copied into the bundle
	/usr/bin/find "$CONTENTS/Frameworks" -mindepth 1 -maxdepth 1 ! -name "libveyon-core.dylib" ! -name "libkldap-light.dylib" \
		! -name "libvncclient.*.dylib" ! -name "libvncserver.*.dylib" -exec /bin/rm -rf {} +
	/usr/bin/find "$CONTENTS/PlugIns" -mindepth 1 -maxdepth 1 ! -name "veyon" -exec /bin/rm -rf {} +
	/bin/rm -rf "$CONTENTS/_CodeSignature" "$CONTENTS/Resources/qt.conf"

	/bin/mkdir -p "$CONTENTS/PlugIns/crypto"
	/bin/cp "$QCA_OSSL_PLUGIN" "$CONTENTS/PlugIns/crypto/"

	# macdeployqt looks up the frameworks of the plugins it copies itself only in the directories of the
	# frameworks deployed before, which fails for QtSvg as nothing else uses it. Plugins which are already
	# part of the bundle are treated like the application's own code and have their frameworks deployed.
	for PLUGIN in iconengines/libqsvgicon.dylib imageformats/libqsvg.dylib; do
		if [ -f "$QT_PLUGIN_DIR/$PLUGIN" ]; then
			/bin/mkdir -p "$CONTENTS/PlugIns/$(dirname "$PLUGIN")"
			/bin/cp "$QT_PLUGIN_DIR/$PLUGIN" "$CONTENTS/PlugIns/$PLUGIN"
		fi
	done

	set --
	for EXECUTABLE in "$CONTENTS/MacOS"/*; do
		[ "$(basename "$EXECUTABLE")" = "$NAME" ] || set -- "$@" "-executable=$EXECUTABLE"
	done

	# OpenSSL only loads providers from this directory (VeyonCore::setupApplicationParameters()); the legacy
	# provider is needed for the DES based VNC authentication
	if [ -n "$OPENSSL_LEGACY_PROVIDER" ]; then
		/bin/mkdir -p "$CONTENTS/Frameworks/ossl-modules"
		/bin/cp "$OPENSSL_LEGACY_PROVIDER" "$CONTENTS/Frameworks/ossl-modules/"
		/bin/chmod u+w "$CONTENTS/Frameworks/ossl-modules/$(basename "$OPENSSL_LEGACY_PROVIDER")"
		set -- "$@" "-executable=$CONTENTS/Frameworks/ossl-modules/$(basename "$OPENSSL_LEGACY_PROVIDER")"
	fi

	# @rpath references (e.g. of the plugins above) are resolved through the runtime search paths of the
	# main executable, so let macdeployqt see the Qt library directory while it runs
	/usr/bin/install_name_tool -add_rpath "$QT_LIB_DIR" "$CONTENTS/MacOS/$NAME" 2>/dev/null || true

	OUTPUT="$("$MACDEPLOYQT" "$APP" -no-codesign "-verbose=${VEYON_MACOS_DEPLOY_VERBOSITY:-1}" "-libpath=$QT_LIB_DIR" "$@" 2>&1)" ||
		fail "macdeployqt failed for $NAME.app: $OUTPUT"
	case "$OUTPUT" in
		*ERROR*) fail "macdeployqt failed for $NAME.app: $OUTPUT" ;;
	esac

	/usr/bin/install_name_tool -delete_rpath "$QT_LIB_DIR" "$CONTENTS/MacOS/$NAME" 2>/dev/null || true

	[ -f "$CONTENTS/Resources/qt.conf" ] || printf '[Paths]\nPlugins = PlugIns\n' > "$CONTENTS/Resources/qt.conf"

	# translations of Qt itself are looked up next to the Veyon translations
	if [ -d "$QT_TRANSLATIONS_DIR" ] && [ -d "$CONTENTS/Resources/translations" ]; then
		for QM in "$QT_TRANSLATIONS_DIR"/qt_[a-z][a-z].qm "$QT_TRANSLATIONS_DIR"/qt_[a-z][a-z]_[A-Z][A-Z].qm \
				  "$QT_TRANSLATIONS_DIR"/qtbase_*.qm; do
			if [ -f "$QM" ]; then
				/bin/cp "$QM" "$CONTENTS/Resources/translations/"
			fi
		done
	fi

	# nothing may refer to libraries which are not part of the bundle or the system
	/usr/bin/find "$CONTENTS" -type f | while IFS= read -r FILE; do
		is_macho "$FILE" || continue
		ID="$(/usr/bin/otool -D "$FILE" | /usr/bin/tail -n +2)"
		FOREIGN="$(/usr/bin/otool -L "$FILE" | /usr/bin/tail -n +2 | /usr/bin/awk '{ print $1 }' |
			/usr/bin/grep -v -x -F -e "$ID" |
			/usr/bin/grep -v -e '^/usr/lib/' -e '^/System/Library/' -e '^@rpath/' -e '^@executable_path/' -e '^@loader_path/' || true)"
		[ -z "$FOREIGN" ] || fail "$FILE refers to libraries outside of the bundle: $FOREIGN"
		# every @rpath reference has to be satisfied by the bundle's Frameworks directory
		/usr/bin/otool -L "$FILE" | /usr/bin/tail -n +2 | /usr/bin/awk '{ print $1 }' | /usr/bin/grep '^@rpath/' |
			/usr/bin/grep -v -x -F -e "$ID" | while IFS= read -r REFERENCE; do
			[ -e "$CONTENTS/Frameworks/${REFERENCE#@rpath/}" ] || fail "$FILE refers to missing $REFERENCE"
		done || exit 1
	done

	# sign from the inside out: libraries and plugins, frameworks, helper programs, bundle
	/usr/bin/find "$CONTENTS/Frameworks" "$CONTENTS/PlugIns" -type f -name "*.dylib" | while IFS= read -r FILE; do
		sign "$FILE" || exit 1
	done
	for FRAMEWORK in "$CONTENTS/Frameworks"/*.framework; do
		[ -d "$FRAMEWORK" ] || continue
		sign "$FRAMEWORK"
	done
	for EXECUTABLE in "$CONTENTS/MacOS"/*; do
		[ "$(basename "$EXECUTABLE")" = "$NAME" ] && continue
		sign --identifier "io.veyon.$(basename "$EXECUTABLE")" --entitlements "$ENTITLEMENTS" "$EXECUTABLE"
	done
	sign --entitlements "$ENTITLEMENTS" "$APP"

	/usr/bin/codesign --verify --deep --strict "$APP" || fail "signature of $APP is not valid"
done
