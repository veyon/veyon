// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include "BuiltinDirectory.h"
#include "BuiltinDirectoryConfiguration.h"
#include "Configuration/JsonStore.h"
#include "VeyonConfiguration.h"

// the plugin implements the proxy; the test compiles BuiltinDirectory.cpp only
IMPLEMENT_CONFIG_PROXY(BuiltinDirectoryConfiguration)

// The builtin directory's DNS name per computer (05-tls.md §4 WP7 details): stored in the existing
// JSON, provided as DirectoryObject::dnsHostName(), and never a source of address authority
class BuiltinDirectoryDnsNameTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void dnsNameFromConfiguration()
	{
		QTemporaryDir directory;
		Configuration::JsonStore store{Configuration::Store::Scope::System, directory.filePath(QStringLiteral("c.json"))};
		VeyonConfiguration configuration{&store};
		BuiltinDirectoryConfiguration builtinConfiguration{&configuration};

		const DirectoryObject location(DirectoryObject::Type::Location, QStringLiteral("Room 1"));
		DirectoryObject withDnsName(DirectoryObject::Type::Host, QStringLiteral("PC 1"), QStringLiteral("192.0.2.11"), {}, {},
									{}, location.uid());
		withDnsName.setDnsHostName(QStringLiteral("pc1.school.example"));
		const DirectoryObject withoutDnsName(DirectoryObject::Type::Host, QStringLiteral("PC 2"), QStringLiteral("192.0.2.12"),
											 {}, {}, {}, location.uid());
		// stored JSON can't take away the authority of the builtin directory's addresses
		auto forgedFlag = withoutDnsName.toJson();
		forgedFlag[QStringLiteral("Name")] = QStringLiteral("PC 3");
		forgedFlag[QStringLiteral("Uid")] = QUuid::createUuid().toString();
		forgedFlag[QStringLiteral("AddressIsAuthoritative")] = false;

		builtinConfiguration.setDirectoryObjects({location.toJson(), withDnsName.toJson(), withoutDnsName.toJson(), forgedFlag});
		QCOMPARE(builtinConfiguration.directoryObjects().at(1).toObject().value(QStringLiteral("DnsHostName")).toString(),
				 QStringLiteral("pc1.school.example"));

		BuiltinDirectory builtinDirectory(builtinConfiguration, nullptr);
		builtinDirectory.update();

		const auto locations = builtinDirectory.objects(builtinDirectory.rootObject());
		QCOMPARE(locations.size(), 1);
		const auto computers = builtinDirectory.objects(locations.first());
		QCOMPARE(computers.size(), 3);
		for (const auto& computer : computers)
		{
			QVERIFY(computer.isAddressAuthoritative());
			QCOMPARE(computer.dnsHostName(), computer.name() == QLatin1String("PC 1") ? QStringLiteral("pc1.school.example") : QString());
		}
	}
};


QTEST_GUILESS_MAIN(BuiltinDirectoryDnsNameTest)
#include "BuiltinDirectoryDnsNameTest.moc"
