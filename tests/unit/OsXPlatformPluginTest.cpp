// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QCoreApplication>
#include <QtTest>

#include "OsXCoreFunctions.h"
#include "OsXFilesystemFunctions.h"
#include "OsXInputDeviceFunctions.h"
#include "OsXNetworkFunctions.h"
#include "OsXServiceFunctions.h"
#include "OsXSessionFunctions.h"
#include "OsXUserFunctions.h"
#include "PlatformPluginInterface.h"
#include "PluginManager.h"
#include "VeyonCore.h"

class OsXPlatformPluginTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void platformPluginIsLoaded()
	{
		const auto pluginUid = Plugin::Uid{QStringLiteral("557107e3-22f6-4637-92d8-c3eb08e2ed5a")};
		QCOMPARE(VeyonCore::pluginManager().pluginName(pluginUid), QStringLiteral("OsXPlatformPlugin"));
		// the plugin has to provide its own implementation of all seven interfaces
		auto& platform = VeyonCore::platform();
		QVERIFY(dynamic_cast<OsXCoreFunctions*>(&platform.coreFunctions()));
		QVERIFY(dynamic_cast<OsXFilesystemFunctions*>(&platform.filesystemFunctions()));
		QVERIFY(dynamic_cast<OsXInputDeviceFunctions*>(&platform.inputDeviceFunctions()));
		QVERIFY(dynamic_cast<OsXNetworkFunctions*>(&platform.networkFunctions()));
		QVERIFY(dynamic_cast<OsXServiceFunctions*>(&platform.serviceFunctions()));
		QVERIFY(dynamic_cast<OsXSessionFunctions*>(&platform.sessionFunctions()));
		QVERIFY(dynamic_cast<OsXUserFunctions*>(&platform.userFunctions()));
	}
};

int main(int argc, char** argv)
{
	QCoreApplication app(argc, argv);
	VeyonCore core(&app, VeyonCore::Component::CLI, QStringLiteral("OsXPlatformPluginTest"));
	OsXPlatformPluginTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "OsXPlatformPluginTest.moc"
