// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <winsock2.h>

#include <windows.h>

#include <QDir>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "Configuration/JsonStore.h"
#include "SecretStore.h"
#include "TlsDefaultHostCertificate.h"
#include "VeyonConfiguration.h"
#include "WindowsTrustedDirectory.h"

#include <aclapi.h>
#include <map>
#include <sddl.h>

using DaclCheck = WindowsTrustedDirectory::DaclCheck;

// the production descriptor of %ProgramData%\Veyon and %ProgramData%\Veyon\tls
static constexpr auto TrustedDescriptor = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";


// in-memory SecretStore backend
class TrustedDirectoryTestSecrets : public SecretStore::Backend
{
public:
	std::optional<Veyon::Crypto::SecureBuffer> readSecret(const QString& key) override
	{
		const auto it = m_secrets.find(key);
		if (it == m_secrets.end())
		{
			return {};
		}
		return it->second.clone();
	}

	bool writeSecret(const QString& key, const Veyon::Crypto::SecureBuffer& value) override
	{
		m_secrets[key] = value.clone();
		return true;
	}

	bool removeSecret(const QString& key) override
	{
		m_secrets.erase(key);
		return true;
	}

	QStringList secretKeys() override
	{
		QStringList keys;
		for (const auto& entry : m_secrets)
		{
			keys.append(entry.first);
		}
		return keys;
	}

	std::optional<bool> secretExists(const QString& key) override
	{
		return m_secrets.find(key) != m_secrets.end();
	}

	bool isAvailable() override
	{
		return true;
	}

	bool prepareStorage() override
	{
		return true;
	}

private:
	std::map<QString, Veyon::Crypto::SecureBuffer> m_secrets;
};


// Directories only SYSTEM and Administrators may change (TLS host certificate, 05-tls.md §2a;
// SecretStore). Needs an elevated process (the owner is set to Administrators).
class WindowsTrustedDirectoryTest : public QObject
{
	Q_OBJECT
private:
	QTemporaryDir m_directory;

	QString path(const QString& name) const
	{
		return QDir::toNativeSeparators(m_directory.filePath(name));
	}

	static bool isValid(const QString& path, DaclCheck daclCheck, bool* isUntrusted = nullptr)
	{
		return WindowsTrustedDirectory::open(path, daclCheck, isUntrusted).isValid();
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_directory.isValid());
		if (WindowsTrustedDirectory::create(path(QStringLiteral("probe")), TrustedDescriptor) == false ||
			isValid(path(QStringLiteral("probe")), DaclCheck::None) == false)
		{
			QSKIP("needs an elevated process");
		}
	}

	void productionDescriptor()
	{
		const auto directory = path(QStringLiteral("trusted"));
		QVERIFY(WindowsTrustedDirectory::create(directory, TrustedDescriptor));
		QVERIFY(isValid(directory, DaclCheck::None));
		QVERIFY(isValid(directory, DaclCheck::ReadOnlyForOthers));
		// users may read: not good enough for the secret store
		QVERIFY(isValid(directory, DaclCheck::TrustedOnly) == false);

		// an existing directory is accepted unless the creation is required
		QVERIFY(WindowsTrustedDirectory::create(directory, TrustedDescriptor));
		QVERIFY(WindowsTrustedDirectory::create(directory, TrustedDescriptor, true) == false);
	}

	void refusedDescriptors_data()
	{
		QTest::addColumn<QString>("descriptor");

		QTest::newRow("users may modify") << QStringLiteral("O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)");
		QTest::newRow("users may create subdirectories")
			<< QStringLiteral("O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200ad;;;BU)");
		QTest::newRow("creator owner full access (inherit only)")
			<< QStringLiteral("O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICIIO;FA;;;CO)");
		QTest::newRow("generic write for users") << QStringLiteral("O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GW;;;BU)");
		QTest::newRow("everyone full access") << QStringLiteral("O:BAD:P(A;OICI;FA;;;WD)");
	}

	void refusedDescriptors()
	{
		QFETCH(QString, descriptor);
		static int counter = 0;
		const auto directory = path(QStringLiteral("refused-%1").arg(++counter));
		QVERIFY(WindowsTrustedDirectory::create(directory, reinterpret_cast<LPCWSTR>(descriptor.utf16())));

		bool isUntrusted = false;
		QVERIFY(isValid(directory, DaclCheck::ReadOnlyForOthers, &isUntrusted) == false);
		QVERIFY(isUntrusted);
		QVERIFY(isValid(directory, DaclCheck::None));
	}

	// a junction is refused and renamed itself, never its target
	// a DACL set without SE_DACL_PROTECTED at creation counts as protected (GetSecurityInfo() reports
	// legacy, not auto-inherited DACLs that way and inheritance never reaches them), so the
	// inheritance is turned on afterwards like an administrator would in the Explorer
	void unprotectedDaclRefused()
	{
		const auto directory = path(QStringLiteral("unprotected"));
		QVERIFY(WindowsTrustedDirectory::create(directory, TrustedDescriptor));
		QVERIFY(isValid(directory, DaclCheck::ReadOnlyForOthers));

		PSECURITY_DESCRIPTOR descriptor = nullptr;
		QVERIFY(ConvertStringSecurityDescriptorToSecurityDescriptorW(TrustedDescriptor, SDDL_REVISION_1, &descriptor,
																	 nullptr));
		const auto freeDescriptor = qScopeGuard([descriptor]() { LocalFree(descriptor); });
		PACL dacl = nullptr;
		BOOL daclPresent = FALSE;
		BOOL daclDefaulted = FALSE;
		QVERIFY(GetSecurityDescriptorDacl(descriptor, &daclPresent, &dacl, &daclDefaulted));
		auto nativePath = QDir::toNativeSeparators(directory).toStdWString();
		QCOMPARE(SetNamedSecurityInfoW(nativePath.data(), SE_FILE_OBJECT,
									   DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, nullptr,
									   nullptr, dacl, nullptr),
				 DWORD(ERROR_SUCCESS));

		bool isUntrusted = false;
		QVERIFY(isValid(directory, DaclCheck::ReadOnlyForOthers, &isUntrusted) == false);
		QVERIFY(isUntrusted);
	}

	void junction()
	{
		const auto target = path(QStringLiteral("junction-target"));
		QVERIFY(WindowsTrustedDirectory::create(target, TrustedDescriptor));
		QFile file(target + QStringLiteral("\\keep.txt"));
		QVERIFY(file.open(QFile::WriteOnly));
		file.close();

		const auto junctionPath = path(QStringLiteral("junction"));
		QCOMPARE(QProcess::execute(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), junctionPath, target}),
				 0);
		QVERIFY(WindowsTrustedDirectory::isReparsePoint(junctionPath));
		bool isUntrusted = false;
		QVERIFY(isValid(junctionPath, DaclCheck::None, &isUntrusted) == false);
		QVERIFY(isUntrusted);

		QVERIFY(WindowsTrustedDirectory::moveAside(junctionPath));
		QVERIFY(QFileInfo::exists(junctionPath) == false);
		QVERIFY(QFileInfo::exists(target + QStringLiteral("\\keep.txt")));
	}

	// configured TLS/HostCertificateFile: written only into a prepared directory below a trusted parent
	void configuredCertificateDirectory()
	{
		TrustedDirectoryTestSecrets secrets;
		SecretStore::setTestBackend(&secrets, VeyonCore::InitializationFlag::SecretStore);
		TlsDefaultHostCertificate::setSkipWindowsDirectoryChecks(false);

		Configuration::JsonStore store(Configuration::Store::Scope::System, m_directory.filePath(QStringLiteral("config.json")));
		VeyonConfiguration configuration(&store);

		const auto parent = path(QStringLiteral("veyon"));
		QVERIFY(WindowsTrustedDirectory::create(parent, TrustedDescriptor));

		TlsDefaultHostCertificate::HostIdentity identity;
		identity.hostName = QStringLiteral("pc01");

		// missing configured directory: not created
		configuration.setTlsHostCertificateFile(parent + QStringLiteral("\\missing\\host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(configuration, identity), TlsDefaultHostCertificate::Result::Failed);

		// directory users may write to
		const QString userWritable = parent + QStringLiteral("\\user-writable");
		QVERIFY(WindowsTrustedDirectory::create(userWritable, L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)"));
		configuration.setTlsHostCertificateFile(userWritable + QStringLiteral("\\host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(configuration, identity), TlsDefaultHostCertificate::Result::Failed);
		QVERIFY(QFileInfo::exists(userWritable + QStringLiteral("\\host-cert.pem")) == false);

		// prepared directory
		const QString prepared = parent + QStringLiteral("\\tls");
		QVERIFY(WindowsTrustedDirectory::create(prepared, TrustedDescriptor));
		configuration.setTlsHostCertificateFile(prepared + QStringLiteral("\\host-cert.pem"));
		QCOMPARE(TlsDefaultHostCertificate::provision(configuration, identity), TlsDefaultHostCertificate::Result::Created);
		QCOMPARE(TlsDefaultHostCertificate::provision(configuration, identity), TlsDefaultHostCertificate::Result::Usable);

		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}
};


QTEST_GUILESS_MAIN(WindowsTrustedDirectoryTest)
#include "WindowsTrustedDirectoryTest.moc"
