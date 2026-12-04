// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "LinuxServerHostKeyPolicy.h"

#include <linux/magic.h>

// Whether a session server may get the TLS host key (threat model T-PROC-02, WP6 review M2/R1)
class LinuxServerHostKeyPolicyTest : public QObject
{
	Q_OBJECT
private:
	static constexpr auto ServerFilePath = "/usr/bin/veyon-server";

	static QString failure(bool statSucceeded, uid_t owner, mode_t mode, const QByteArray& suidDumpable,
						   quint32 fileSystemType = EXT4_SUPER_MAGIC)
	{
		return LinuxServerHostKeyPolicy::nonDumpableFromExecFailure(QLatin1String(ServerFilePath), statSucceeded,
																	owner, mode, fileSystemType, suidDumpable);
	}

private Q_SLOTS:
	// the session side decides by the logind type like veyon-service; only x11 is sure
	void possiblyWithheld_data()
	{
		QTest::addColumn<QString>("sessionType");
		QTest::addColumn<bool>("ptraceRestricted");
		QTest::addColumn<bool>("possiblyWithheld");

		QTest::newRow("x11") << QStringLiteral("x11") << false << false;
		QTest::newRow("wayland") << QStringLiteral("wayland") << false << true;
		QTest::newRow("wayland, Yama") << QStringLiteral("wayland") << true << false;
		QTest::newRow("tty (SSH)") << QStringLiteral("tty") << false << true;
		QTest::newRow("no session (service)") << QString{} << false << true;
		QTest::newRow("no session, Yama") << QString{} << true << false;
		QTest::newRow("mir") << QStringLiteral("mir") << false << true;
	}

	void possiblyWithheld()
	{
		QFETCH(QString, sessionType);
		QFETCH(bool, ptraceRestricted);
		QFETCH(bool, possiblyWithheld);

		QCOMPARE(LinuxServerHostKeyPolicy::isPossiblyWithheld(sessionType, ptraceRestricted), possiblyWithheld);
		// consistent with the service: whenever it could refuse, the session side is unsure
		if (sessionType == QLatin1String("wayland") || sessionType.isEmpty() == false)
		{
			LinuxServerHostKeyPolicy::Conditions conditions;
			conditions.runAsSessionUser = sessionType == QLatin1String("wayland");
			conditions.ptraceRestricted = ptraceRestricted;
			if (LinuxServerHostKeyPolicy::refusal(conditions).isEmpty() == false)
			{
				QVERIFY(LinuxServerHostKeyPolicy::isPossiblyWithheld(sessionType, ptraceRestricted));
			}
		}
	}

	void nonDumpableFromExec_data()
	{
		QTest::addColumn<bool>("statSucceeded");
		QTest::addColumn<uint>("owner");
		QTest::addColumn<uint>("mode");
		QTest::addColumn<QByteArray>("suidDumpable");
		QTest::addColumn<bool>("holds");

		QTest::newRow("0711 root, suid_dumpable 0") << true << 0u << 0100711u << QByteArray("0\n") << true;
		QTest::newRow("0711 root, suid_dumpable 2") << true << 0u << 0100711u << QByteArray("2\n") << true;
		QTest::newRow("0700 root") << true << 0u << 0100700u << QByteArray("0\n") << true;
		QTest::newRow("0711 root, suid_dumpable 1") << true << 0u << 0100711u << QByteArray("1\n") << false;
		QTest::newRow("suid_dumpable unreadable") << true << 0u << 0100711u << QByteArray() << false;
		QTest::newRow("suid_dumpable garbage") << true << 0u << 0100711u << QByteArray("x") << false;
		QTest::newRow("0755 root") << true << 0u << 0100755u << QByteArray("0\n") << false;
		QTest::newRow("0751 root (group readable)") << true << 0u << 0100751u << QByteArray("0\n") << false;
		QTest::newRow("0715 root (other readable)") << true << 0u << 0100715u << QByteArray("0\n") << false;
		QTest::newRow("0711 owned by user") << true << 1000u << 0100711u << QByteArray("0\n") << false;
		QTest::newRow("stat failed") << false << 0u << 0100711u << QByteArray("0\n") << false;
	}

	void nonDumpableFromExec()
	{
		QFETCH(bool, statSucceeded);
		QFETCH(uint, owner);
		QFETCH(uint, mode);
		QFETCH(QByteArray, suidDumpable);
		QFETCH(bool, holds);

		QCOMPARE(failure(statSucceeded, uid_t(owner), mode_t(mode), suidDumpable).isEmpty(), holds);
	}

	// mode 0711 only counts where the kernel decides about read access by the mode bits (WP6 review R2)
	void nonDumpableFromExecFileSystem_data()
	{
		QTest::addColumn<quint32>("fileSystemType");
		QTest::addColumn<bool>("holds");

		// FUSE_SUPER_MAGIC is not in linux/magic.h
		static constexpr quint32 FuseSuperMagic = 0x65735546;

		QTest::newRow("ext2/3/4") << quint32(EXT4_SUPER_MAGIC) << true;
		QTest::newRow("xfs") << quint32(XFS_SUPER_MAGIC) << true;
		QTest::newRow("btrfs") << quint32(BTRFS_SUPER_MAGIC) << true;
		// signed f_type of a 32 bit system, converted like in LinuxServerProcess
		QTest::newRow("btrfs, 32 bit f_type") << quint32(long(qint32(BTRFS_SUPER_MAGIC))) << true;
		QTest::newRow("f2fs") << quint32(F2FS_SUPER_MAGIC) << true;
		QTest::newRow("tmpfs") << quint32(TMPFS_MAGIC) << true;
		QTest::newRow("overlayfs") << quint32(OVERLAYFS_SUPER_MAGIC) << true;
		QTest::newRow("zfs") << quint32(0x2fc12fc1) << true;
		QTest::newRow("nfs") << quint32(NFS_SUPER_MAGIC) << false;
		QTest::newRow("fuse") << FuseSuperMagic << false;
		QTest::newRow("msdos/vfat") << quint32(MSDOS_SUPER_MAGIC) << false;
		QTest::newRow("squashfs (not listed)") << quint32(SQUASHFS_MAGIC) << false;
		QTest::newRow("statfs failed") << quint32(0) << false;
	}

	void nonDumpableFromExecFileSystem()
	{
		QFETCH(quint32, fileSystemType);
		QFETCH(bool, holds);

		const auto result = failure(true, 0, 0100711, "0\n", fileSystemType);
		QCOMPARE(result.isEmpty(), holds);
		if (holds == false)
		{
			QVERIFY(result.contains(QLatin1String("file system")));
		}
	}

	void refusal_data()
	{
		QTest::addColumn<bool>("runAsSessionUser");
		QTest::addColumn<bool>("ptraceRestricted");
		QTest::addColumn<bool>("systemdRun");
		QTest::addColumn<bool>("nonDumpableFromExec");
		QTest::addColumn<bool>("allowed");
		QTest::addColumn<QString>("cause");

		// root server (X11)
		QTest::newRow("root") << false << false << false << false << true << QString();
		QTest::newRow("root, systemd-run") << false << false << true << false << true << QString();
		// Yama is sufficient on every launch path
		QTest::newRow("Yama, direct") << true << true << false << false << true << QString();
		QTest::newRow("Yama, systemd-run") << true << true << true << false << true << QString();
		// the execve-level condition only for the direct launch (R1)
		QTest::newRow("0711, direct") << true << false << false << true << true << QString();
		QTest::newRow("0711, systemd-run") << true << false << true << true << false << QStringLiteral("systemd-run");
		QTest::newRow("readable, direct") << true << false << false << false << false << QStringLiteral("mode 0711");
		QTest::newRow("readable, systemd-run") << true << false << true << false << false << QStringLiteral("systemd-run");
	}

	void refusal()
	{
		QFETCH(bool, runAsSessionUser);
		QFETCH(bool, ptraceRestricted);
		QFETCH(bool, systemdRun);
		QFETCH(bool, nonDumpableFromExec);
		QFETCH(bool, allowed);
		QFETCH(QString, cause);

		LinuxServerHostKeyPolicy::Conditions conditions;
		conditions.runAsSessionUser = runAsSessionUser;
		conditions.ptraceRestricted = ptraceRestricted;
		conditions.launchedThroughSystemdRun = systemdRun;
		conditions.nonDumpableFromExecFailure = nonDumpableFromExec ? QString() : failure(true, 0, 0100755, "0");

		const auto refusal = LinuxServerHostKeyPolicy::refusal(conditions);
		QCOMPARE(refusal.isEmpty(), allowed);
		if (allowed == false)
		{
			QVERIFY(refusal.contains(cause));
			QVERIFY(refusal.contains(QLatin1String("set kernel.yama.ptrace_scope >= 1")));
		}
	}

	// defaults refuse
	void defaults()
	{
		QVERIFY(LinuxServerHostKeyPolicy::refusal({}).isEmpty() == false);
	}
};


QTEST_GUILESS_MAIN(LinuxServerHostKeyPolicyTest)
#include "LinuxServerHostKeyPolicyTest.moc"
