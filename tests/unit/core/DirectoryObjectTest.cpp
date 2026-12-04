// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "DirectoryObject.h"

// UIDs of directory objects are persisted (e.g. in the configuration of locations and in the
// master's state), so they must stay UUIDs version 5 of the same names
class DirectoryObjectTest : public QObject
{
	Q_OBJECT
private:
	static const QUuid& directoryObjectNamespace()
	{
		static const QUuid uuid(QStringLiteral("8a6c479e-243e-4ccb-8e5a-0ddf5cf3c7d0"));
		return uuid;
	}

private Q_SLOTS:
	void uidsAreNameBasedUuids()
	{
		const DirectoryObject withDirectoryAddress(DirectoryObject::Type::Host, QStringLiteral("pc1"),
												   QStringLiteral("pc1.example.org"), {},
												   QStringLiteral("cn=pc1,ou=Räume,dc=example,dc=org"));
		QCOMPARE(withDirectoryAddress.uid(),
				 QUuid::createUuidV5(directoryObjectNamespace(), QStringLiteral("cn=pc1,ou=Räume,dc=example,dc=org")));
		QCOMPARE(withDirectoryAddress.uid().version(), QUuid::Sha1);
		QCOMPARE(withDirectoryAddress.uid().variant(), QUuid::DCE);

		const DirectoryObject root(DirectoryObject::Type::Root, {});
		QCOMPARE(root.uid(), QUuid::createUuidV5(directoryObjectNamespace(), QByteArrayLiteral("Root")));

		const auto parentUid = QUuid::createUuid();
		for (int i = 0; i < 100; ++i)
		{
			const auto name = QStringLiteral("Computer ✓ %1").arg(i);
			const DirectoryObject host(DirectoryObject::Type::Host, name, QStringLiteral("10.0.0.%1").arg(i),
									   QStringLiteral("00:11:22:33:44:%1").arg(i, 2, 10, QLatin1Char('0')), {}, {},
									   parentUid);
			QCOMPARE(host.uid(), QUuid::createUuidV5(directoryObjectNamespace(), name + host.hostAddress() + host.macAddress() + parentUid.toString()));
		}
	}

	// one hash object per thread: the UIDs do not depend on the thread
	void uidsInOtherThreads()
	{
		const auto expected = DirectoryObject(DirectoryObject::Type::Location, QStringLiteral("Room 1")).uid();
		QUuid other;
		auto thread = QThread::create([&other]() {
			other = DirectoryObject(DirectoryObject::Type::Location, QStringLiteral("Room 1")).uid();
		});
		thread->start();
		QVERIFY(thread->wait(10000));
		delete thread;
		QCOMPARE(other, expected);
	}
};

QTEST_GUILESS_MAIN(DirectoryObjectTest)

#include "DirectoryObjectTest.moc"
