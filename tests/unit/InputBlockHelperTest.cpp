// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// veyon-input-helper and its client InputBlockHelper: the helper serves only a parent process
// which was started by the service and only for the user of the active session of a seat, takes
// commands from the inherited stdin only, also blocks devices which appear later and releases
// the devices when it is told to, when stdin is closed and when its parent is gone.
//
// The test build of the helper takes the device directory (regular files, locked instead of
// grabbed), the directory with the seats of the login manager and the program it trusts from the
// environment. This test is that program: the test process stands for the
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
#include <cstdio>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

constexpr auto HelperVariable = "VEYON_INPUT_HELPER_TEST_BINARY";
constexpr auto ProgramVariable = "VEYON_INPUT_HELPER_TEST_PROGRAM";
constexpr auto DeviceDirectoryVariable = "VEYON_INPUT_HELPER_TEST_DEVICE_DIRECTORY";
constexpr auto SeatDirectoryVariable = "VEYON_INPUT_HELPER_TEST_SEAT_DIRECTORY";
constexpr auto DeviceLimit = 256;



// the process using the helper through InputBlockHelper: executes the commands read from stdin
// and reports "<result> <PID of the helper> <whether blocking is in effect>"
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
		std::cout << (result ? "ok " : "err ") << helper.helperProcessId() << (helper.isBlocked() ? " 1" : " 0") << std::endl;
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
	struct Answer
	{
		QByteArray result;
		qint64 helperPid = 0;
		bool blocking = false;
	};

	// devices and a seat whose active session belongs to the given user
	struct Environment
	{
		QTemporaryDir devices;
		QTemporaryDir seats;

		explicit Environment(int deviceCount, uid_t activeUser = ::getuid())
		{
			for (int i = 0; i < deviceCount; ++i)
			{
				addDevice(i);
			}
			// not an event device
			QFile other(devices.filePath(QStringLiteral("mouse0")));
			(void)other.open(QFile::WriteOnly);
			setActiveUser(activeUser);
		}

		bool isValid() const
		{
			return devices.isValid() && seats.isValid();
		}

		bool addDevice(int index) const
		{
			QFile device(devices.filePath(QStringLiteral("event%1").arg(index)));
			return device.open(QFile::WriteOnly);
		}

		bool removeDevice(int index) const
		{
			return QFile::remove(devices.filePath(QStringLiteral("event%1").arg(index)));
		}

		// like the login manager: a new file replaces the old one
		bool setActiveUser(uid_t user) const
		{
			const auto seatFilePath = seats.filePath(QStringLiteral("seat0"));
			QFile seat(seatFilePath + QStringLiteral(".new"));
			return seat.open(QFile::WriteOnly) &&
				seat.write("# This is private data. Do not parse.\nIS_SEAT0=1\nACTIVE=2\nACTIVE_UID=" +
						   QByteArray::number(user) + "\nSESSIONS=2 c1\nUIDS=1 2\n") > 0 &&
				seat.flush() &&
				::rename(QFile::encodeName(seat.fileName()).constData(), QFile::encodeName(seatFilePath).constData()) == 0;
		}

		QProcessEnvironment processEnvironment() const
		{
			auto environment = QProcessEnvironment::systemEnvironment();
			environment.insert(QLatin1String(ProgramVariable), QCoreApplication::applicationFilePath());
			environment.insert(QLatin1String(DeviceDirectoryVariable), devices.path());
			environment.insert(QLatin1String(SeatDirectoryVariable), seats.path());
			return environment;
		}

		void start(QProcess& process, const QString& mode) const
		{
			process.setProcessEnvironment(processEnvironment());
			process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
			process.start(QCoreApplication::applicationFilePath(), {mode});
		}

		int blockedCount(qint64 helperPid) const
		{
			return openDeviceCount(helperPid, devices.path());
		}

		// whether the helper has the file open which has this name now
		bool holdsDevice(qint64 helperPid, int index) const
		{
			const auto target = devices.filePath(QStringLiteral("event%1").arg(index));
			const QDir descriptors(QStringLiteral("/proc/%1/fd").arg(helperPid));
			const auto entries = descriptors.entryInfoList(QDir::Files | QDir::System | QDir::NoDotAndDotDot);
			for (const auto& entry : entries)
			{
				if (entry.symLinkTarget() == target)
				{
					return true;
				}
			}
			return false;
		}
	};

	static Answer execute(QProcess& client, const QByteArray& command)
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
		return {answer.value(0), answer.value(1).toLongLong(), answer.value(2) == "1"};
	}

	static qint64 childProcessId(qint64 pid)
	{
		QFile children(QStringLiteral("/proc/%1/task/%1/children").arg(pid));
		return children.open(QFile::ReadOnly) ? children.readAll().trimmed().split(' ').value(0).toLongLong() : 0;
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

	void blocksAndUnblocks()
	{
		const Environment environment(3);
		QVERIFY(environment.isValid());

		QProcess client;
		environment.start(client, QStringLiteral("--client"));
		QVERIFY(client.waitForStarted());

		// nothing to unblock, which starts no helper
		auto answer = execute(client, "unblock");
		QCOMPARE(answer.result, QByteArray("ok"));
		QCOMPARE(answer.helperPid, qint64(0));

		answer = execute(client, "block");
		QCOMPARE(answer.result, QByteArray("ok"));
		QVERIFY(answer.blocking);
		const auto helperPid = answer.helperPid;
		QVERIFY(helperPid > 0);
		QCOMPARE(environment.blockedCount(helperPid), 3);

		// idempotent
		answer = execute(client, "block");
		QCOMPARE(answer.result, QByteArray("ok"));
		QCOMPARE(answer.helperPid, helperPid);
		QCOMPARE(environment.blockedCount(helperPid), 3);

		answer = execute(client, "unblock");
		QCOMPARE(answer.result, QByteArray("ok"));
		QVERIFY(answer.blocking == false);
		QCOMPARE(environment.blockedCount(helperPid), 0);

		QCOMPARE(execute(client, "block").result, QByteArray("ok"));
		QCOMPARE(environment.blockedCount(helperPid), 3);

		// the helper ends with its stdin
		QCOMPARE(execute(client, "stop").result, QByteArray("ok"));
		QVERIFY(isGone(helperPid));

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	// more devices than the helper keeps track of: no success is reported
	void reportsDevicesLeftOut()
	{
		const Environment environment(DeviceLimit + 50);
		QVERIFY(environment.isValid());

		QProcess client;
		environment.start(client, QStringLiteral("--client"));
		QVERIFY(client.waitForStarted());

		const auto answer = execute(client, "block");
		QCOMPARE(answer.result, QByteArray("err"));
		QVERIFY(answer.blocking);
		QCOMPARE(environment.blockedCount(answer.helperPid), DeviceLimit);

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	// a keyboard plugged in while the input is blocked must not work
	void blocksDevicesAppearingLater()
	{
		const Environment environment(0);
		QVERIFY(environment.isValid());

		QProcess client;
		environment.start(client, QStringLiteral("--client"));
		QVERIFY(client.waitForStarted());

		const auto answer = execute(client, "block");
		QCOMPARE(answer.result, QByteArray("ok"));
		const auto helperPid = answer.helperPid;
		QCOMPARE(environment.blockedCount(helperPid), 0);

		QVERIFY(environment.addDevice(0));
		QVERIFY(environment.addDevice(1));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 2, 5000);

		// unplugged and plugged in again under the same name
		QVERIFY(environment.removeDevice(1));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 1, 5000);
		QVERIFY(environment.addDevice(1));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 2, 5000);

		// ... also faster than the helper looks: the device held is not the one of that name
		QVERIFY(environment.removeDevice(0) && environment.addDevice(0));
		QTRY_VERIFY_WITH_TIMEOUT(environment.holdsDevice(helperPid, 0), 5000);

		// not while the input is not blocked
		QCOMPARE(execute(client, "unblock").result, QByteArray("ok"));
		QVERIFY(environment.addDevice(2));
		QTest::qWait(1500);
		QCOMPARE(environment.blockedCount(helperPid), 0);

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	// two processes blocking at the same time: the input stays blocked until both unblock
	void secondHelperTakesOver()
	{
		const Environment environment(2);
		QVERIFY(environment.isValid());

		QProcess first;
		environment.start(first, QStringLiteral("--client"));
		QVERIFY(first.waitForStarted());
		QProcess second;
		environment.start(second, QStringLiteral("--client"));
		QVERIFY(second.waitForStarted());

		const auto firstAnswer = execute(first, "block");
		QCOMPARE(firstAnswer.result, QByteArray("ok"));
		QCOMPARE(environment.blockedCount(firstAnswer.helperPid), 2);

		// the devices are taken, which is no success, but blocking is in effect
		const auto secondAnswer = execute(second, "block");
		QCOMPARE(secondAnswer.result, QByteArray("err"));
		QVERIFY(secondAnswer.blocking);
		QCOMPARE(environment.blockedCount(secondAnswer.helperPid), 0);

		QCOMPARE(execute(first, "unblock").result, QByteArray("ok"));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(secondAnswer.helperPid), 2, 5000);

		QCOMPARE(execute(second, "unblock").result, QByteArray("ok"));
		QCOMPARE(environment.blockedCount(secondAnswer.helperPid), 0);

		for (auto* client : {&first, &second})
		{
			client->closeWriteChannel();
			QVERIFY(client->waitForFinished());
		}
	}

	// only the user sitting at the computer, and only as long as that is the case
	void servesOnlyUserOfActiveSession()
	{
		const auto otherUser = ::getuid() + 1;
		const Environment environment(2, otherUser);
		QVERIFY(environment.isValid());

		QProcess client;
		environment.start(client, QStringLiteral("--client"));
		QVERIFY(client.waitForStarted());

		// The session is locked while another one is in front (e.g. the user switched to a
		// console): no success, but the request is kept ...
		auto answer = execute(client, "block");
		QCOMPARE(answer.result, QByteArray("err"));
		QVERIFY(answer.blocking);
		const auto helperPid = answer.helperPid;
		QCOMPARE(environment.blockedCount(helperPid), 0);

		// ... and carried out when the user switches back to the locked session
		QVERIFY(environment.setActiveUser(::getuid()));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 2, 5000);

		// another session becomes the active one and gets its input devices back ...
		QVERIFY(environment.setActiveUser(otherUser));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 0, 5000);

		// ... until the blocked session is the active one again
		QVERIFY(environment.setActiveUser(::getuid()));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 2, 5000);

		// unblocked while another session is in front: nothing happens on return
		QVERIFY(environment.setActiveUser(otherUser));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 0, 5000);
		answer = execute(client, "unblock");
		QCOMPARE(answer.result, QByteArray("ok"));
		QVERIFY(answer.blocking == false);
		QVERIFY(environment.setActiveUser(::getuid()));
		QTest::qWait(1500);
		QCOMPARE(environment.blockedCount(helperPid), 0);

		// and blocking works again afterwards
		QCOMPARE(execute(client, "block").result, QByteArray("ok"));
		QCOMPARE(environment.blockedCount(helperPid), 2);

		// a login manager without any seat for this user, e.g. a remote session
		QVERIFY(QFile::remove(environment.seats.filePath(QStringLiteral("seat0"))));
		QTRY_COMPARE_WITH_TIMEOUT(environment.blockedCount(helperPid), 0, 5000);
		QCOMPARE(execute(client, "block").result, QByteArray("err"));
		QCOMPARE(environment.blockedCount(helperPid), 0);

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	// no login manager which records seats (neither systemd-logind nor elogind): as without the
	// restriction to the active session
	void servesEveryUserWithoutSeatDirectory()
	{
		const Environment environment(2, ::getuid() + 1);
		QVERIFY(environment.isValid());

		auto processEnvironment = environment.processEnvironment();
		processEnvironment.insert(QLatin1String(SeatDirectoryVariable), environment.seats.filePath(QStringLiteral("missing")));

		QProcess client;
		client.setProcessEnvironment(processEnvironment);
		client.setProcessChannelMode(QProcess::ForwardedErrorChannel);
		client.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--client")});
		QVERIFY(client.waitForStarted());

		const auto answer = execute(client, "block");
		QCOMPARE(answer.result, QByteArray("ok"));
		QCOMPARE(environment.blockedCount(answer.helperPid), 2);

		client.closeWriteChannel();
		QVERIFY(client.waitForFinished());
	}

	void releasesDevicesWhenParentIsGone_data()
	{
		QTest::addColumn<bool>("stdinStaysOpen");
		// stdin of the helper ends with the parent
		QTest::newRow("stdin closed") << false;
		// stdin of the helper is a pipe of this process
		QTest::newRow("stdin open") << true;
	}

	void releasesDevicesWhenParentIsGone()
	{
		QFETCH(bool, stdinStaysOpen);

		const Environment environment(2);
		QVERIFY(environment.isValid());

		QProcess parent;
		environment.start(parent, stdinStaysOpen ? QStringLiteral("--forwarder") : QStringLiteral("--client"));
		QVERIFY(parent.waitForStarted());

		qint64 helperPid = 0;
		if (stdinStaysOpen)
		{
			parent.write("block\n");
			QVERIFY(parent.waitForReadyRead(10000));
			QCOMPARE(parent.readAllStandardOutput(), QByteArray("ok\n"));
			helperPid = childProcessId(parent.processId());
		}
		else
		{
			const auto answer = execute(parent, "block");
			QCOMPARE(answer.result, QByteArray("ok"));
			helperPid = answer.helperPid;
		}
		QVERIFY(helperPid > 0);
		QCOMPARE(environment.blockedCount(helperPid), 2);

		::kill(pid_t(parent.processId()), SIGKILL);

		QTRY_VERIFY_WITH_TIMEOUT(isGone(helperPid), 5000);
		QVERIFY(parent.state() == QProcess::NotRunning || parent.waitForFinished());
	}

	void rejectsInvalidCommands()
	{
		const Environment environment(1);
		QVERIFY(environment.isValid());

		QProcess forwarder;
		environment.start(forwarder, QStringLiteral("--forwarder"));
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

		const Environment environment(1);
		QVERIFY(environment.isValid());

		auto helperEnvironment = environment.processEnvironment();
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
