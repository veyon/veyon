#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Configures and builds the plugin-local CMake project against an official Veyon SDK.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK_ENV="${SDK_ENV:-$SCRIPT_DIR/sdk/env.sh}"
if [ -z "${VEYON_SRC:-}" ] && [ -f "$SDK_ENV" ]; then
	# shellcheck disable=SC1090
	. "$SDK_ENV"
fi

: "${VEYON_VERSION:?VEYON_VERSION is not set}"
: "${VEYON_SRC:?VEYON_SRC is not set}"
: "${VEYON_WIN:?VEYON_WIN is not set}"
: "${QT_HEADERS:?QT_HEADERS is not set}"
: "${QT_MKSPEC:?QT_MKSPEC is not set}"
: "${QT_HOST_TOOLS:?QT_HOST_TOOLS is not set}"
: "${QCA_HEADERS:?QCA_HEADERS is not set}"
: "${MINGW_TOOLCHAIN_FILE:?MINGW_TOOLCHAIN_FILE is not set}"

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build-windows}"
OUTPUT_DIR="${OUTPUT_DIR:-$SCRIPT_DIR/dist}"

cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" -G Ninja \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_TOOLCHAIN_FILE="$MINGW_TOOLCHAIN_FILE" \
	-DVEYON_VERSION="$VEYON_VERSION" \
	-DVEYON_SRC="$VEYON_SRC" \
	-DVEYON_WIN="$VEYON_WIN" \
	-DQT_HEADERS="$QT_HEADERS" \
	-DQT_MKSPEC="$QT_MKSPEC" \
	-DQT_HOST_TOOLS="$QT_HOST_TOOLS" \
	-DQCA_HEADERS="$QCA_HEADERS" \
	-DSCREENRECORDER_OUTPUT_DIR="$OUTPUT_DIR"

cmake --build "$BUILD_DIR" --target screenrecorder

echo "Built $OUTPUT_DIR/screenrecorder.dll"
