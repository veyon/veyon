// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>

#include "Configuration/Object.h"
#include "Configuration/Property.h"
#include "Configuration/SecretField.h"
#include "Configuration/SecretPropertyRegistry.h"
#include "Configuration/UiMapping.h"
#include "SecretStore.h"
#include "VeyonCore.h"

#include <map>
#include <memory>

using Configuration::SecretField;
using Configuration::SecretReference;
using Veyon::Crypto::SecureBuffer;

// SecretField (09-ui.md §6.1): the states shown, the privilege handling and the secret written or
// removed only when the configuration is applied
class SecretFieldTest : public QObject
{
	Q_OBJECT
private:
	class MemorySecrets : public SecretStore::Backend
	{
	public:
		std::optional<SecureBuffer> readSecret(const QString& key) override
		{
			const auto it = m_secrets.find(key);
			if (it == m_secrets.end())
			{
				return {};
			}
			return it->second.clone();
		}

		bool writeSecret(const QString& key, const SecureBuffer& value) override
		{
			if (m_failWrites)
			{
				return false;
			}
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

		bool prepareStorage() override
		{
			return true;
		}

		bool isAvailable() override
		{
			return true;
		}

		std::optional<bool> secretExists(const QString& key) override
		{
			if (m_existsUnknown)
			{
				return {};
			}
			return m_secrets.find(key) != m_secrets.end();
		}

		bool m_failWrites = false;
		bool m_existsUnknown = false;
		std::map<QString, SecureBuffer> m_secrets;
	};

	static constexpr auto SecretKey = QLatin1String("secretfieldtest/password");

	MemorySecrets m_secrets;
	Configuration::Object m_configuration;
	const Configuration::TypedProperty<SecretReference>* m_property = nullptr;
	const Configuration::TypedProperty<SecretReference>* m_unregisteredProperty = nullptr;

	void setPrivileged(bool privileged)
	{
		SecretStore::setTestBackend(privileged ? &m_secrets : nullptr,
									privileged ? VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::SecretStore) :
												 VeyonCore::InitializationFlags());
	}

	QByteArray storedValue() const
	{
		const auto it = m_secrets.m_secrets.find(SecretKey);
		return it == m_secrets.m_secrets.end() ? QByteArray{} : it->second.toUnprotectedByteArray();
	}

private Q_SLOTS:
	void initTestCase()
	{
		new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::Configurator, QStringLiteral("SecretFieldTest"),
					  VeyonCore::minimalInitialization());

		QVERIFY(Configuration::SecretPropertyRegistry::add({QStringLiteral("SecretFieldTest"), QStringLiteral("Password"),
															SecretKey, false},
														   Plugin::Uid{QStringLiteral("3c3f9a52-1d27-4bfb-8f43-65a77cd4d0a1")},
														   QStringLiteral("SecretFieldTest")));

		m_property = new Configuration::TypedProperty<SecretReference>(
			&m_configuration, QStringLiteral("Password"), QStringLiteral("SecretFieldTest"),
			SecretReference::defaultValue(SecretKey), Configuration::Property::Flag::Standard);
		m_unregisteredProperty = new Configuration::TypedProperty<SecretReference>(
			&m_configuration, QStringLiteral("Unregistered"), QStringLiteral("SecretFieldTest"),
			SecretReference::defaultValue(QStringLiteral("secretfieldtest/unregistered")),
			Configuration::Property::Flag::Standard);
	}

	void init()
	{
		m_secrets.m_secrets.clear();
		m_secrets.m_failWrites = false;
		m_secrets.m_existsUnknown = false;
		m_configuration.removeValue(QStringLiteral("Password"), QStringLiteral("SecretFieldTest"));
		setPrivileged(true);
	}

	void cleanupTestCase()
	{
		SecretStore::setTestBackend(nullptr, VeyonCore::InitializationFlags());
	}

	void notSet()
	{
		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);

		QCOMPARE(field.state(), SecretField::State::NotSet);
		QCOMPARE(field.stateText(), QStringLiteral("not set"));
		QVERIFY(field.changeButton()->isEnabled());
		QVERIFY(field.removeButton()->isEnabled() == false);
	}

	void storedSecurely()
	{
		m_secrets.m_secrets[SecretKey] = SecureBuffer::fromByteArray("secret");

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);

		QCOMPARE(field.state(), SecretField::State::StoredSecurely);
		QCOMPARE(field.stateText(), QStringLiteral("stored securely"));
		QVERIFY(field.removeButton()->isEnabled());
	}

	void unreadable()
	{
		m_secrets.m_existsUnknown = true;

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);

		// not shown as "not set": it may be stored, and removing it stays possible
		QCOMPARE(field.state(), SecretField::State::Unreadable);
		QVERIFY(field.changeButton()->isEnabled());
		QVERIFY(field.removeButton()->isEnabled());
	}

	void legacyValue()
	{
		m_property->setVariantValue(QStringLiteral("AAAA-legacy-ciphertext"));

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);

		QCOMPARE(field.state(), SecretField::State::LegacyValue);
		QCOMPARE(field.stateText(), QStringLiteral("legacy value, will be migrated"));

		// unprivileged as well: the configuration tells
		setPrivileged(false);
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);
		QCOMPARE(field.state(), SecretField::State::LegacyValue);
	}

	void unprivileged()
	{
		setPrivileged(false);

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);

		QCOMPARE(field.state(), SecretField::State::Unknown);
		QVERIFY(field.changeButton()->isEnabled() == false);
		QVERIFY(field.removeButton()->isEnabled() == false);
		QCOMPARE(field.toolTip(), QStringLiteral("Administrator privileges required"));

		// nothing is written without privileges
		field.setPendingSecret(SecureBuffer::fromByteArray("secret"));
		QVERIFY(field.applyPendingChange() == false);
		QVERIFY(m_secrets.m_secrets.empty());
	}

	void notRegistered()
	{
		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_unregisteredProperty, &field);

		QCOMPARE(field.state(), SecretField::State::NotRegistered);
		QVERIFY(field.changeButton()->isEnabled() == false);
	}

	void storeOnApply()
	{
		m_property->setVariantValue(QStringLiteral("AAAA-legacy-ciphertext"));

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);
		Configuration::UiMapping::connectWidgetToProperty(*m_property, &field);

		QSignalSpy configurationChangedSpy(&m_configuration, &Configuration::Object::configurationChanged);
		field.setPendingSecret(SecureBuffer::fromByteArray("new secret"));

		// the configurator enables "Apply", nothing is stored yet
		QVERIFY(configurationChangedSpy.count() >= 1);
		QCOMPARE(field.pendingChange(), SecretField::PendingChange::Store);
		QVERIFY(m_secrets.m_secrets.empty());

		QVERIFY(field.applyPendingChange());
		QCOMPARE(storedValue(), QByteArray("new secret"));
		QCOMPARE(field.pendingChange(), SecretField::PendingChange::None);
		QCOMPARE(field.state(), SecretField::State::StoredSecurely);
		// the legacy value is replaced by the reference
		QCOMPARE(m_property->variantValue().toString(), SecretReference(SecretKey).toString());

		// nothing pending: nothing to do
		QVERIFY(field.applyPendingChange());
	}

	void removeOnApply()
	{
		m_secrets.m_secrets[SecretKey] = SecureBuffer::fromByteArray("secret");

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);

		field.setPendingRemoval();
		QVERIFY(m_secrets.m_secrets.empty() == false);
		QVERIFY(field.removeButton()->isEnabled() == false);

		QVERIFY(field.applyPendingChange());
		QVERIFY(m_secrets.m_secrets.empty());
		QCOMPARE(field.state(), SecretField::State::NotSet);
	}

	void failedWriteKeepsPendingChange()
	{
		m_secrets.m_failWrites = true;

		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);
		field.setPendingSecret(SecureBuffer::fromByteArray("secret"));

		QVERIFY(field.applyPendingChange() == false);
		QCOMPARE(field.pendingChange(), SecretField::PendingChange::Store);
	}

	void resetDropsPendingChange()
	{
		SecretField field;
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);
		field.setPendingSecret(SecureBuffer::fromByteArray("secret"));

		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);
		QCOMPARE(field.pendingChange(), SecretField::PendingChange::None);
		QVERIFY(field.applyPendingChange());
		QVERIFY(m_secrets.m_secrets.empty());
	}

	// passwords of a loaded settings file held by the configurator: a field created after they were
	// shown (e.g. the page of a plugin selected again) neither loses nor hides them
	void pendingSecretsAndRecreatedField()
	{
		const auto otherKey = QStringLiteral("secretfieldtest/withoutField");
		m_secrets.m_secrets[SecretKey] = SecureBuffer::fromByteArray("stored secret");

		Configuration::PendingSecrets pendingSecrets;
		pendingSecrets.set(SecretKey, SecureBuffer::fromByteArray("secret of the file"));
		pendingSecrets.set(otherKey, SecureBuffer::fromByteArray("other secret"));

		auto field = std::make_unique<SecretField>();
		Configuration::UiMapping::initWidgetFromProperty(*m_property, field.get());
		pendingSecrets.show({field.get()});
		QCOMPARE(field->pendingChange(), SecretField::PendingChange::Store);

		// the field is replaced by a new one
		field = std::make_unique<SecretField>();
		Configuration::UiMapping::initWidgetFromProperty(*m_property, field.get());
		QCOMPARE(field->pendingChange(), SecretField::PendingChange::None);
		QCOMPARE(storedValue(), QByteArray("stored secret"));

		// applied without showing them again: written nevertheless, also the one without field
		QVERIFY(pendingSecrets.apply({field.get()}));
		QCOMPARE(storedValue(), QByteArray("secret of the file"));
		QCOMPARE(m_secrets.m_secrets.at(otherKey).toUnprotectedByteArray(), QByteArray("other secret"));
		QCOMPARE(field->state(), SecretField::State::StoredSecurely);
		QVERIFY(pendingSecrets.contains(SecretKey) == false);

		// shown again by the new field; a value the user enters afterwards wins
		pendingSecrets.set(SecretKey, SecureBuffer::fromByteArray("second file"));
		pendingSecrets.show({field.get()});
		QCOMPARE(field->pendingChange(), SecretField::PendingChange::Store);
		field->setPendingSecret(SecureBuffer::fromByteArray("entered by the user"));
		pendingSecrets.show({field.get()});
		// also if the field is replaced by a new one before the configuration is applied
		field = std::make_unique<SecretField>();
		Configuration::UiMapping::initWidgetFromProperty(*m_property, field.get());
		pendingSecrets.show({field.get()});
		QCOMPARE(field->pendingChange(), SecretField::PendingChange::Store);
		// a failed write of the field keeps the secret here
		m_secrets.m_failWrites = true;
		QVERIFY(pendingSecrets.apply({field.get()}) == false);
		QVERIFY(pendingSecrets.contains(SecretKey));
		m_secrets.m_failWrites = false;
		field = std::make_unique<SecretField>();
		Configuration::UiMapping::initWidgetFromProperty(*m_property, field.get());
		QVERIFY(pendingSecrets.apply({field.get()}));
		QCOMPARE(storedValue(), QByteArray("entered by the user"));
		QVERIFY(pendingSecrets.contains(SecretKey) == false);

		// the same for a secret the user removes in the field
		pendingSecrets.set(SecretKey, SecureBuffer::fromByteArray("third file"));
		pendingSecrets.show({field.get()});
		field->setPendingRemoval();
		field = std::make_unique<SecretField>();
		Configuration::UiMapping::initWidgetFromProperty(*m_property, field.get());
		pendingSecrets.show({field.get()});
		QCOMPARE(field->pendingChange(), SecretField::PendingChange::Remove);
		QVERIFY(pendingSecrets.apply({field.get()}));
		QVERIFY(m_secrets.m_secrets.find(SecretKey) == m_secrets.m_secrets.end());

		// an empty password removes the secret; a failed write keeps it pending
		pendingSecrets.set(SecretKey, SecureBuffer{});
		pendingSecrets.set(otherKey, SecureBuffer::fromByteArray("third secret"));
		m_secrets.m_failWrites = true;
		QVERIFY(pendingSecrets.apply({}) == false);
		QVERIFY(pendingSecrets.contains(otherKey));
		m_secrets.m_failWrites = false;
		QVERIFY(pendingSecrets.apply({}));
		QVERIFY(m_secrets.m_secrets.find(SecretKey) == m_secrets.m_secrets.end());
		QCOMPARE(m_secrets.m_secrets.at(otherKey).toUnprotectedByteArray(), QByteArray("third secret"));

		// dropped by a reset of the configurator
		pendingSecrets.set(SecretKey, SecureBuffer::fromByteArray("dropped"));
		pendingSecrets.clear();
		QVERIFY(pendingSecrets.apply({field.get()}));
		QVERIFY(m_secrets.m_secrets.find(SecretKey) == m_secrets.m_secrets.end());
	}

	// the password of a loaded settings file (configurator): pending in the field of its secret key,
	// the stored secret is replaced on apply and untouched by a reset
	void pendingSecretOfLoadedFile()
	{
		m_secrets.m_secrets[SecretKey] = SecureBuffer::fromByteArray("stored secret");

		SecretField field;
		QVERIFY(field.secretKey().isEmpty());
		Configuration::UiMapping::initWidgetFromProperty(*m_property, &field);
		QCOMPARE(field.secretKey(), SecretKey);

		field.setPendingSecret(SecureBuffer::fromByteArray("secret of the file"));
		QCOMPARE(storedValue(), QByteArray("stored secret"));
		field.reset();
		QCOMPARE(field.pendingChange(), SecretField::PendingChange::None);
		QVERIFY(field.applyPendingChange());
		QCOMPARE(storedValue(), QByteArray("stored secret"));

		field.setPendingSecret(SecureBuffer::fromByteArray("secret of the file"));
		QVERIFY(field.applyPendingChange());
		QCOMPARE(storedValue(), QByteArray("secret of the file"));
	}
};


int main(int argc, char** argv)
{
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
	{
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);
	SecretFieldTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "SecretFieldTest.moc"
