// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtTest>

#include "Configuration/JsonStore.h"
#include "Configuration/SecretField.h"
#include "LdapConfiguration.h"
#include "LdapConfigurationPage.h"
#include "ModalDriver.h"
#include "VeyonConfiguration.h"

// The LDAP test buttons use the stored bind password, while SecretField stores a changed one only when
// the configuration is applied: with a pending change they ask to apply first instead of testing the
// old password or none (review A1).
class LdapConfigurationPageTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void initTestCase()
	{
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::Configurator,
					  QStringLiteral("LdapConfigurationPageTest"), VeyonCore::minimalInitialization());
	}

	void pendingBindPasswordIsNotTested()
	{
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		Configuration::JsonStore store(Configuration::Store::Scope::System, directory.filePath(QStringLiteral("c.json")));
		VeyonConfiguration configuration(&store);
		LdapConfiguration ldapConfiguration(&configuration);
		// nothing listens there: a bind attempt would fail with a connection error instead
		ldapConfiguration.setServerHost(QStringLiteral("127.0.0.1"));
		ldapConfiguration.setServerPort(1);
		ldapConfiguration.setUseBindCredentials(true);
		ldapConfiguration.setBindDn(QStringLiteral("cn=veyon,dc=example,dc=org"));

		LdapConfigurationPage page(ldapConfiguration);
		const auto bindPassword = page.findChild<Configuration::SecretField*>(QStringLiteral("bindPassword"));
		QVERIFY(bindPassword);
		bindPassword->setPendingSecret(Veyon::Crypto::SecureBuffer::fromByteArray("new password"));
		QCOMPARE(bindPassword->pendingChange(), Configuration::SecretField::PendingChange::Store);

		for (const auto& buttonName : {QStringLiteral("testBindInteractively"), QStringLiteral("testBaseDn")})
		{
			const auto button = page.findChild<QPushButton*>(buttonName);
			QVERIFY(button);
			QString text;
			QString title;
			{
				ModalDriver driver({[&](QWidget* widget) {
					title = widget->windowTitle();
					ModalDriver::answer(QMessageBox::Ok, &text)(widget);
				}});
				button->click();
				QVERIFY(driver.isDone());
			}
#ifndef Q_OS_MACOS
			// QMessageBox::setWindowTitle() does nothing on macOS (message boxes have no title there)
			QCOMPARE(title, QStringLiteral("LDAP test"));
#endif
			QVERIFY2(text.contains(QStringLiteral("apply the configuration first")), qPrintable(text));
		}
	}
};


int main(int argc, char** argv)
{
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	LdapConfigurationPageTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "LdapConfigurationPageTest.moc"
