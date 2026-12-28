// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>

#include "Configuration/Object.h"
#include "Configuration/Property.h"
#include "Configuration/SecretPropertyRegistry.h"
#include "SecretField.h"
#include "SecretStore.h"

namespace Configuration {

SecretField::SecretField(QWidget* parent) :
	QWidget(parent),
	m_stateLabel(new QLabel(this)),
	m_changeButton(new QPushButton(tr("Change…"), this)),
	m_removeButton(new QPushButton(tr("Remove"), this))
{
	auto layout = new QHBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(m_stateLabel, 1);
	layout->addWidget(m_changeButton);
	layout->addWidget(m_removeButton);

	m_stateLabel->setTextFormat(Qt::PlainText);
	m_stateLabel->setWordWrap(true);

	setFocusProxy(m_changeButton);

	connect(m_changeButton, &QPushButton::clicked, this, &SecretField::changeSecret);
	connect(m_removeButton, &QPushButton::clicked, this, &SecretField::removeSecret);

	updateWidgets();
}



SecretField::~SecretField() = default;



void SecretField::setSecretProperty(const Property* property)
{
	m_property = property;
	m_pendingChange = PendingChange::None;
	m_pendingSecret = {};

	updateState();
	updateWidgets();
}



QString SecretField::stateText() const
{
	switch (m_state)
	{
	case State::NotSet: return tr("not set");
	case State::StoredSecurely: return tr("stored securely");
	case State::LegacyValue: return tr("legacy value, will be migrated");
	case State::Unknown: return tr("requires administrator privileges");
	case State::Unreadable: return tr("stored, but not readable");
	case State::NotRegistered: return tr("not available");
	}

	return {};
}



QString SecretField::secretKey() const
{
	return m_property ? SecretPropertyRegistry::ownReference(*m_property).key() : QString{};
}



void SecretField::setPendingSecret(Veyon::Crypto::SecureBuffer&& secret)
{
	if (secret.isEmpty())
	{
		return;
	}

	m_pendingSecret = std::move(secret);
	m_pendingChange = PendingChange::Store;

	updateWidgets();
	notifyConfigurationChanged();
	Q_EMIT pendingChangeChanged();
}



void SecretField::setPendingRemoval()
{
	m_pendingSecret = {};
	m_pendingChange = PendingChange::Remove;

	updateWidgets();
	notifyConfigurationChanged();
	Q_EMIT pendingChangeChanged();
}



bool SecretField::applyPendingChange()
{
	if (m_pendingChange == PendingChange::None || m_property == nullptr)
	{
		return true;
	}

	const auto reference = SecretPropertyRegistry::ownReference(*m_property);
	if (reference.isValid() == false || SecretStore::isAvailable() == false)
	{
		return false;
	}

	if (m_pendingChange == PendingChange::Store)
	{
		if (SecretStore::write(reference.key(), m_pendingSecret) == false)
		{
			vCritical() << "failed to store secret" << reference.key();
			return false;
		}
	}
	else if (SecretStore::remove(reference.key()) == false)
	{
		vCritical() << "failed to remove secret" << reference.key();
		return false;
	}

	// replaces a legacy value, which would otherwise be migrated over the new state later
	m_property->setVariantValue(reference.toString());

	m_pendingChange = PendingChange::None;
	m_pendingSecret = {};

	updateState();
	updateWidgets();
	Q_EMIT pendingChangeChanged();

	return true;
}



void SecretField::changeSecret()
{
	QDialog dialog(this);
	dialog.setWindowTitle(tr("Change secret"));

	auto layout = new QFormLayout(&dialog);
	auto secretEdit = new QLineEdit(&dialog);
	auto confirmationEdit = new QLineEdit(&dialog);
	auto mismatchLabel = new QLabel(tr("The values do not match."), &dialog);
	auto buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);

	secretEdit->setEchoMode(QLineEdit::Password);
	confirmationEdit->setEchoMode(QLineEdit::Password);
	mismatchLabel->setVisible(false);

	layout->addRow(tr("New value:"), secretEdit);
	layout->addRow(tr("Confirmation:"), confirmationEdit);
	layout->addRow(mismatchLabel);
	layout->addRow(buttonBox);

	const auto updateButtons = [=]() {
		const auto matches = secretEdit->text() == confirmationEdit->text();
		buttonBox->button(QDialogButtonBox::Ok)->setEnabled(secretEdit->text().isEmpty() == false && matches);
		mismatchLabel->setVisible(confirmationEdit->text().isEmpty() == false && matches == false);
	};
	connect(secretEdit, &QLineEdit::textChanged, &dialog, updateButtons);
	connect(confirmationEdit, &QLineEdit::textChanged, &dialog, updateButtons);
	connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	updateButtons();

	if (dialog.exec() == QDialog::Accepted)
	{
		auto plainText = secretEdit->text().toUtf8();
		setPendingSecret(Veyon::Crypto::SecureBuffer::fromByteArray(plainText));
		plainText.fill(0);
	}

	secretEdit->clear();
	confirmationEdit->clear();
}



void SecretField::removeSecret()
{
	if (QMessageBox::question(this, tr("Remove secret"),
							  tr("Do you really want to remove the stored secret? It is removed when the "
								 "configuration is applied.")) == QMessageBox::Yes)
	{
		setPendingRemoval();
	}
}



void SecretField::updateState()
{
	if (m_property == nullptr || SecretPropertyRegistry::isRegistered(*m_property) == false)
	{
		m_state = State::NotRegistered;
	}
	else if (SecretReference::isLegacyValue(m_property->variantValue().toString()))
	{
		m_state = State::LegacyValue;
	}
	else if (SecretStore::isAvailable() == false)
	{
		m_state = State::Unknown;
	}
	else
	{
		const auto reference = SecretPropertyRegistry::ownReference(*m_property);
		const auto exists = SecretStore::exists(reference.key());
		m_state = exists.has_value() ? (*exists ? State::StoredSecurely : State::NotSet) : State::Unreadable;
	}
}



void SecretField::updateWidgets()
{
	const auto editable = SecretStore::isAvailable() && m_state != State::NotRegistered;

	switch (m_pendingChange)
	{
	case PendingChange::None: m_stateLabel->setText(stateText()); break;
	case PendingChange::Store: m_stateLabel->setText(tr("changed, will be stored securely when applied")); break;
	case PendingChange::Remove: m_stateLabel->setText(tr("will be removed when applied")); break;
	}

	m_changeButton->setEnabled(editable);
	m_removeButton->setEnabled(editable && m_pendingChange != PendingChange::Remove &&
							   (m_pendingChange == PendingChange::Store || m_state == State::StoredSecurely ||
								m_state == State::LegacyValue || m_state == State::Unreadable));

	if (SecretStore::isAvailable() == false)
	{
		setToolTip(tr("Administrator privileges required"));
	}
	else if (m_state == State::NotRegistered)
	{
		setToolTip(tr("This secret property is not registered with its secret key. See the log file for details."));
	}
	else
	{
		setToolTip({});
	}
}



void SecretField::notifyConfigurationChanged()
{
	// the property keeps its value (the reference), so tell the configurator that there is
	// something to apply
	if (m_property)
	{
		if (auto object = m_property->configurationObject())
		{
			Q_EMIT object->configurationChanged();
		}
	}
}



void PendingSecrets::set(const QString& secretKey, Veyon::Crypto::SecureBuffer&& secret)
{
	m_secrets.insert_or_assign(secretKey, std::move(secret));
}



void PendingSecrets::show(const QList<SecretField*>& fields)
{
	for (auto field : fields)
	{
		connect(field, &SecretField::pendingChangeChanged, this, &PendingSecrets::followField, Qt::UniqueConnection);

		const auto secret = m_secrets.find(field->secretKey());
		if (secret == m_secrets.end() || field->pendingChange() != SecretField::PendingChange::None)
		{
			continue;
		}
		if (secret->second.isEmpty())
		{
			field->setPendingRemoval();
		}
		else
		{
			field->setPendingSecret(secret->second.clone());
		}
	}
}



void PendingSecrets::followField()
{
	const auto field = qobject_cast<SecretField*>(sender());
	const auto secret = field ? m_secrets.find(field->secretKey()) : m_secrets.end();
	if (secret == m_secrets.end())
	{
		return;
	}

	switch (field->pendingChange())
	{
	case SecretField::PendingChange::Store: secret->second = field->m_pendingSecret.clone(); break;
	case SecretField::PendingChange::Remove: secret->second = {}; break;
	// written by the field
	case SecretField::PendingChange::None: m_secrets.erase(secret); break;
	}
}



bool PendingSecrets::apply(const QList<SecretField*>& fields)
{
	// a field with a pending change has the value to store (the one held here, see followField());
	// a secret is given up here once it has been written
	for (auto field : fields)
	{
		const auto fieldHasChange = field->pendingChange() != SecretField::PendingChange::None;
		const auto secretKey = field->secretKey();
		if (field->applyPendingChange() == false)
		{
			return false;
		}
		if (fieldHasChange)
		{
			m_secrets.erase(secretKey);
		}
	}

	// secrets without a field, or with one that was created since show()
	while (m_secrets.empty() == false)
	{
		const auto secret = m_secrets.begin();
		const auto stored = secret->second.isEmpty() ? SecretStore::remove(secret->first) : SecretStore::write(secret->first, secret->second);
		if (stored == false)
		{
			vCritical() << "failed to store secret" << secret->first;
			return false;
		}
		for (auto field : fields)
		{
			if (field->secretKey() == secret->first)
			{
				field->reset();
			}
		}
		m_secrets.erase(secret);
	}

	return true;
}

}
