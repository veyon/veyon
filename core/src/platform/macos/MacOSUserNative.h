// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QStringList>

// Objective-C++ helpers (OpenDirectory) used by UserFunctions
namespace MacOSUserNative {

// names of all group records of the local directory node (/Local/Default), i.e. without directory groups
QStringList localGroupNames();

}
