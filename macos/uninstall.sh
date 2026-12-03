#!/bin/sh
# uninstall.sh - remove a Veyon installation made with the installer package
#
# SPDX-FileCopyrightText: 2026 Veyon Community
# SPDX-License-Identifier: GPL-2.0-or-later
#
# usage: sudo "/Library/Application Support/Veyon/veyon-server.app/Contents/Resources/uninstall.sh"
#
# Stops and unregisters the Veyon Service and removes the applications. The configuration
# (/Library/Preferences/com.veyon-solutions.Veyon.plist) and the authentication keys
# (/Library/Application Support/Veyon/keys) are kept.

INSTALL_DIR="/Applications/Veyon"
SERVER_DIR="/Library/Application Support/Veyon"
CLI="$SERVER_DIR/veyon-server.app/Contents/MacOS/veyon-cli"

if [ "$(/usr/bin/id -u)" -ne 0 ]; then
	echo "uninstall.sh: has to be run as root (sudo)" >&2
	exit 1
fi

# succeeds if $1 is an existing directory (not a symbolic link) which only root can write to, see postinstall
is_root_only_directory()
{
	[ -d "$1" ] && [ ! -L "$1" ] && [ "$(/usr/bin/stat -f '%u' "$1")" = "0" ] &&
		[ -z "$(/usr/bin/find "$1" -maxdepth 0 -perm +022)" ] &&
		[ "$(/bin/ls -lde "$1" | /usr/bin/wc -l | /usr/bin/tr -d ' ')" = "1" ]
}

# the command line interface removed below is needed to unregister the service: without it the LaunchDaemon
# would stay registered for a program which does not exist any more. Unregistering a service which is not
# registered succeeds.
if [ -x "$CLI" ]; then
	"$CLI" service stop > /dev/null 2>&1
	if ! "$CLI" service unregister; then
		echo "uninstall.sh: failed to unregister the Veyon Service, nothing has been removed" >&2
		exit 1
	fi
fi

FAILED=0

# only remove the wrapper created by the postinstall script of the package: a regular file (not a symbolic
# link) which runs the command line interface of this installation. postinstall only creates it if nobody but
# root can write to /usr/local and /usr/local/bin; otherwise somebody else could replace the file or a directory
# while it is inspected and removed here, so it is not touched then.
LOCAL_DIR="/usr/local"
BIN_DIR="$LOCAL_DIR/bin"
WRAPPER="$BIN_DIR/veyon-cli"
if is_root_only_directory "$LOCAL_DIR" && is_root_only_directory "$BIN_DIR"; then
	if [ -f "$WRAPPER" ] && [ ! -L "$WRAPPER" ] && /usr/bin/grep -q -F -x "exec \"$CLI\" \"\$@\"" "$WRAPPER"; then
		/bin/rm -f "$WRAPPER" || FAILED=1
	elif [ -e "$WRAPPER" ] || [ -L "$WRAPPER" ]; then
		echo "uninstall.sh: keeping $WRAPPER as it has not been created by the Veyon installer package" >&2
	fi
elif [ -e "$WRAPPER" ] || [ -L "$WRAPPER" ]; then
	echo "uninstall.sh: keeping $WRAPPER as $LOCAL_DIR and $BIN_DIR are not both directories which only root can write to" >&2
fi

/bin/rm -f "$SERVER_DIR/io.veyon.veyon-server.plist" || FAILED=1
/bin/rm -rf "$SERVER_DIR/veyon-server.app" || FAILED=1

# members of group admin can replace entries of /Applications: never delete through a symbolic link
if [ -L "$INSTALL_DIR" ] || { [ -e "$INSTALL_DIR" ] && [ ! -d "$INSTALL_DIR" ]; }; then
	echo "uninstall.sh: not removing anything below $INSTALL_DIR as it is not a directory" >&2
	FAILED=1
elif [ -d "$INSTALL_DIR" ]; then
	# the directory can still be replaced between the check above and the removal: enter it, make sure that this
	# really is the expected one (/bin/pwd asks the system, the builtin of the shell works with the path it
	# remembers) and remove relative to it
	(
		cd -P "$INSTALL_DIR" 2> /dev/null || exit 2
		[ "$(/bin/pwd -P)" = "$INSTALL_DIR" ] || exit 2
		/bin/rm -rf ./veyon-master.app ./veyon-configurator.app || exit 1
		exit 0
	)
	case $? in
		0) ;;
		2)
			echo "uninstall.sh: not removing anything below $INSTALL_DIR as it is not the expected directory" >&2
			FAILED=1
			;;
		*) FAILED=1 ;;
	esac
fi

if [ "$FAILED" -ne 0 ]; then
	echo "uninstall.sh: Veyon has NOT been removed completely, see the messages above" >&2
	exit 1
fi

/bin/rmdir "$INSTALL_DIR" 2> /dev/null
/bin/rmdir "$SERVER_DIR" 2> /dev/null
/usr/sbin/pkgutil --forget io.veyon.veyon > /dev/null 2>&1

echo "Veyon has been removed."
