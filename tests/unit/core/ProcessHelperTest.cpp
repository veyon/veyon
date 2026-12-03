// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QElapsedTimer>
#include <QStandardPaths>
#include <QtTest>

#include "ProcessHelper.h"


// the shell is available on all platforms the unit tests run on (POSIX shell)
class ProcessHelperTest : public QObject
{
	Q_OBJECT

private Q_SLOTS:
	void initTestCase()
	{
		// the cases run small sh scripts (Windows: only with MSYS2 or Git for Windows in PATH)
		if (QStandardPaths::findExecutable(QStringLiteral("sh")).isEmpty())
		{
			QSKIP("sh is not available");
		}
	}

	void existingInterfaceIsUnchanged();
	void successSeparatesStandardOutputAndError();
	void nonZeroExitCodeIsReported();
	void unknownProgramFailsToStart();
	void timeoutKillsProcess();
};


static ProcessHelper shell(const QString& script)
{
	return ProcessHelper(QStringLiteral("sh"), {QStringLiteral("-c"), script});
}



void ProcessHelperTest::existingInterfaceIsUnchanged()
{
	QCOMPARE(shell(QStringLiteral("echo out; echo err >&2")).runAndReadAll(), QByteArray("out\n"));
	QCOMPARE(shell(QStringLiteral("exit 3")).run(), 3);
	QCOMPARE(ProcessHelper(QStringLiteral("veyon-no-such-program"), {}).run(), -1);
}



void ProcessHelperTest::successSeparatesStandardOutputAndError()
{
	const auto result = shell(QStringLiteral("echo out; echo err >&2")).runWithTimeouts(5000, 5000);

	QCOMPARE(result.outcome, ProcessHelper::Outcome::Finished);
	QVERIFY(result.isSuccess());
	QCOMPARE(result.exitStatus, QProcess::NormalExit);
	QCOMPARE(result.exitCode, 0);
	QCOMPARE(result.standardOutput, QByteArray("out\n"));
	QCOMPARE(result.standardError, QByteArray("err\n"));
}



void ProcessHelperTest::nonZeroExitCodeIsReported()
{
	const auto result = shell(QStringLiteral("echo failed >&2; exit 7")).runWithTimeouts(5000, 5000);

	QCOMPARE(result.outcome, ProcessHelper::Outcome::Finished);
	QVERIFY(!result.isSuccess());
	QCOMPARE(result.exitCode, 7);
	QCOMPARE(result.standardError, QByteArray("failed\n"));
}



void ProcessHelperTest::unknownProgramFailsToStart()
{
	const auto result = ProcessHelper(QStringLiteral("veyon-no-such-program"), {}).runWithTimeouts(5000, 5000);

	QCOMPARE(result.outcome, ProcessHelper::Outcome::FailedToStart);
	QVERIFY(!result.isSuccess());
	QVERIFY(result.standardOutput.isEmpty());
}



void ProcessHelperTest::timeoutKillsProcess()
{
	QElapsedTimer timer;
	timer.start();

	const auto result = shell(QStringLiteral("echo started; exec sleep 30")).runWithTimeouts(5000, 300);

	QCOMPARE(result.outcome, ProcessHelper::Outcome::TimedOut);
	QVERIFY(!result.isSuccess());
	QVERIFY(result.standardOutput.isEmpty());
	QVERIFY2(timer.elapsed() < 10000, "process has not been killed");
}


QTEST_MAIN(ProcessHelperTest)

#include "ProcessHelperTest.moc"
