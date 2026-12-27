// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// veyon-input-helper and its client InputBlockHelper: the helper serves only a parent process
// which was started by the service, takes commands from the inherited stdin only and releases
// the devices when it is told to, when stdin is closed and when its parent is gone.
//
// The test build of the helper takes the device directory (regular files) and the program it
// trusts from the environment. This test is that program: the test process stands for the
// service and starts itself again as the process using the helper.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "InputBlockHelper.h"

#include <csignal>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

constexpr auto HelperVariable = "VEYON_INPUT_HELPER_TEST_BINARY";
constexpr auto ProgramVariable = "VEYON_INPUT_HELPER_TEST_PROGRAM";
constexpr auto DeviceDirectoryVariable = "VEYON_INPUT_HELPER_TEST_DEVICE_DIRECTORY";
constexpr auto DeviceLimit = 256;



// the process using the helper through InputBlockHelper: executes the commands read from stdin
// and reports "<result> <PID of the helper>"
int runClient()
{
	InputBlockHelper helper;
	helper.setProgram(qEnvironmentVariable(HelperVariable));

	std::string command;
	while (std::getline(std::cin, command))
	{
		bool result = false;
		if (command == "block")
		{
			result = helper.block();
		}
		else if (command == "unblock")
		{
			result = helper.unblock();
		}
		else if (command == "stop")
		{
			helper.stop();
			result = true;
		}
		std::cout << (result ? "ok " : "err ") << helper.helperProcessId() << std::endl;
	}

	return 0;
}



// a parent of the helper which passes on its own stdin and stdout
int runForwarder()
{
	QProcess helper;
	helper.setInputChannelMode(QProcess::ForwardedInputChannel);
	helper.setProcessChannelMode(QProcess::ForwardedChannels);
	helper.start(qEnvironmentVariable(HelperVariable), QStringList{});
	if (helper.waitForStarted() == false)
	{
		return 100;
	}
	helper.waitForFinished(-1);
	return helper.exitStatus() == QProcess::NormalExit ? helper.exitCode() : 101;
}



bool isGone(qint64 pid)
{
	QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
	if (statFile.open(QFile::ReadOnly) == false)
	{
		return true;
	}

	// a zombie which nobody has waited for yet
	const auto stat = statFile.readAll();
	return stat.mid(stat.lastIndexOf(')') + 1).trimmed().startsWith('Z');
}



int openDeviceCount(qint64 pid, const QString& deviceDirectory)
{
	int count = 0;
	const QDir descriptors(QStringLiteral("/proc/%1/fd").arg(pid));
	const auto entries = descriptors.entryInfoList(QDir::Files | QDir::System | QDir::NoDotAndDotDot);
	for (const auto& entry : entries)
	{
		if (entry.symLinkTarget().startsWith(deviceDirectory + QLatin1Char('/')))
		{
			++count;
		}
	}
	return count;
}

} // namespace



class InputBlockHelperTest : public QObject
{
	Q_OBJECT
private:
	QProcessEnvironment environment(const QString& deviceDirectory) const
	{
		auto environment = QProcessEnvironment::systemEnvironment();
		environment.insert(QLatin1String(ProgramVariable), QCoreApplication::applicationFilePath());
		environment.insert(QLatin1String(DeviceDirectoryVariable), deviceDirectory);
		return environment;
	}

	static bool createDevices(const QString& directory, int count)
	{
		for (int i = 0; i < count; ++i)
		{
			QFile device(QStringLiteral("%1/event%2").arg(directory).arg(i));
			if (device.open(QFile::WriteOnly) == false)
			{
				return false;
			}
		}
		// not an event device
		QFile other(directory + QStringLiteral("/mouse0"));
		return other.open(QFile::WriteOnly);
	}

	// result and PID of the helper
	static std::pair<QByteArray, qint64> execute(QProcess& client, const QByteArray& command)
	{
		client.write(command + '\n');
		while (client.canReadLine() == false)
		{
			if (client.waitForReadyRead(10000) == false)
			{
				return {};
			}
		}
		const auto answer = client.readLine().trimmed().split(' ');
		return {answer.value(0), answer.value(1).toLongLong()};
	}

private Q_SLOTS:
	void initTestCase()
	{
		if (qEnvironmentVariableIsEmpty(HelperVariable) ||
			QFileInfo::exists(qEnvironmentVariable(HelperVariable)) == false)
		{
			QSKIP("test build of veyon-input-helper not available");
		}
	}

	void blocksAndUnblocks_data()
	{
		QTest::addColumn<int>("deviceCount");
		QTest::addColumn<int>("blockedCount");
		QTest::newRow("devices") << 3 << 3;
		// more devices than the helper keeps track of, e.g. appearing while it scans
		QTest::newRow("too many devices") << DeviceLimit + 50 << DeviceLimit;
	}

	void blocksAndUnblocks()
	{
		QFETCH(int, deviceCount);
		QFETCH(int, blockedCount);

		QTemporaryDir devices;
		QVERIFY(devices.isValid());
		QVERIFY(createDevices(devices.path(), deviceCount));

		QProcess client;
		client.setProcessEnvironment(environment(devices.path()));
		client.setProcessChannelMode(QProcess::ForwardedErrorChannel);
		client.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--client")});
		QVERIFY(client.waitForStarted());

		// nothing to unblock, which starts no helper
		QCOMPARE(execute(client, "unblock"), std::make_pair(QByteArray("ok"), qint64(0)));

		const auto blocked = execute(client, "block");
		QCOMPARE(blocked.first, QByteArray("ok"));
		const auto helperPid = blocked.second;
		QVERIFY(helperPid > 0);
		QCOMPARE(openDeviceCount(helperPid, devices.path()), blockedCount);

		// idempotent
		QCOMPARE(execute(client, "block"), std::make_pair(QByteArray("ok"), helperPid));
		QCOMPARE(openDeviceCount(helperPid, devices.path()), blockedCount);

		QCOMPARE(execute(client, "unblock"), std::make_pair(QByteArray("ok"), helperPid));
		QCOMPARE(openDeviceCount(helperPid, devices.path()), 0);

		QCOMPARE(execute(client, "block"), std::make_pair(QByteArray("ok"), helperPid));
		QCOMPARE(openDeviceCount(helperPid, devices.path()), blockedCount);

		// the helper ends with its stdin
		QCOMPARE(execute(client, "stop").first, QByteArray("ok"));
		QVERIFY(isGone(helperPid));

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	void reportsFailureWithoutDevices()
	{
		QTemporaryDir devices;
		QVERIFY(devices.isValid());

		QProcess client;
		client.setProcessEnvironment(environment(devices.path()));
		client.setProcessChannelMode(QProcess::ForwardedErrorChannel);
		client.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--client")});
		QVERIFY(client.waitForStarted());

		QCOMPARE(execute(client, "block").first, QByteArray("err"));

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	void releasesDevicesWhenParentIsGone()
	{
		QTemporaryDir devices;
		QVERIFY(devices.isValid());
		QVERIFY(createDevices(devices.path(), 2));

		QProcess client;
		client.setProcessEnvironment(environment(devices.path()));
		client.setProcessChannelMode(QProcess::ForwardedErrorChannel);
		client.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--client")});
		QVERIFY(client.waitForStarted());

		const auto blocked = execute(client, "block");
		QCOMPARE(blocked.first, QByteArray("ok"));
		const auto helperPid = blocked.second;
		QCOMPARE(openDeviceCount(helperPid, devices.path()), 2);

		client.kill();
		QVERIFY(client.waitForFinished());

		QTRY_VERIFY_WITH_TIMEOUT(isGone(helperPid), 5000);
	}

	void rejectsInvalidCommands()
	{
		QTemporaryDir devices;
		QVERIFY(devices.isValid());
		QVERIFY(createDevices(devices.path(), 1));

		QProcess forwarder;
		forwarder.setProcessEnvironment(environment(devices.path()));
		forwarder.setProcessChannelMode(QProcess::ForwardedErrorChannel);
		forwarder.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--forwarder")});
		QVERIFY(forwarder.waitForStarted());

		forwarder.write("grab\n" + QByteArray(100, 'x') + "\nblock \nunblock\n");
		forwarder.closeWriteChannel();
		QVERIFY(forwarder.waitForFinished());
		QCOMPARE(forwarder.exitCode(), 0);
		QCOMPARE(forwarder.readAllStandardOutput(), QByteArray("err\nerr\nerr\nok\n"));
	}

	void servesOnlyProcessesStartedByService_data()
	{
		QTest::addColumn<QString>("trustedProgram");
		// the parent (this process) is no trusted program
		QTest::newRow("other program") << QStringLiteral("/bin/sh");
		// the parent is one, but was not started by the service (another instance of this program)
		QTest::newRow("no service") << QCoreApplication::applicationFilePath();
	}

	void servesOnlyProcessesStartedByService()
	{
		QFETCH(QString, trustedProgram);

		QTemporaryDir devices;
		QVERIFY(devices.isValid());
		QVERIFY(createDevices(devices.path(), 1));

		auto helperEnvironment = environment(devices.path());
		helperEnvironment.insert(QLatin1String(ProgramVariable), trustedProgram);

		QProcess helper;
		helper.setProcessEnvironment(helperEnvironment);
		helper.setStandardErrorFile(QProcess::nullDevice());
		helper.start(qEnvironmentVariable(HelperVariable), QStringList{});
		QVERIFY(helper.waitForStarted());
		helper.write("block\n");
		QVERIFY(helper.waitForFinished());
		QCOMPARE(helper.exitStatus(), QProcess::NormalExit);
		QCOMPARE(helper.exitCode(), 1);
		QVERIFY(helper.readAllStandardOutput().isEmpty());
	}
};



int main(int argc, char** argv)
{
	QCoreApplication application(argc, argv);

	const auto arguments = application.arguments();
	if (arguments.value(1) == QLatin1String("--client"))
	{
		return runClient();
	}
	if (arguments.value(1) == QLatin1String("--forwarder"))
	{
		return runForwarder();
	}

	InputBlockHelperTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "InputBlockHelperTest.moc"
