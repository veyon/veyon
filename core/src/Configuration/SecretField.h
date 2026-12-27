// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QWidget>

#include "SecureBuffer.h"
#include "VeyonCore.h"

class QLabel;
class QPushButton;

namespace Configuration {

class Property;

// Configurator widget for a SecretReference property (09-ui.md §6.1): shows whether the secret is
// stored, never displays or reads back the secret itself. Change… asks for the new value twice,
// Remove deletes it; both only take effect when the configuration is applied
// (applyPendingChange(), called by the configurator before it saves the configuration). Without
// access to the SecretStore (configurator not elevated) the widget is disabled. The entered value
// is wiped from the UTF-8 copy handed to the SecretStore, not from QLineEdit's internal buffers
// (QLineEdit offers no way to do that).
class VEYON_CORE_EXPORT SecretField : public QWidget
{
	Q_OBJECT
public:
	enum class State {
		NotSet,
		StoredSecurely,
		// the configuration still holds a value of a former password property, which the next
		// privileged start moves to the SecretStore (LegacySecretMigration)
		LegacyValue,
		// unprivileged: whether the secret is stored can't be told
		Unknown,
		// privileged, but the SecretStore could not tell whether the secret is stored (e.g. an
		// unreadable entry); removing it stays possible
		Unreadable,
		// the property is not registered with its secret key (03-secretstore-config.md §3a)
		NotRegistered,
	};
	Q_ENUM(State)

	enum class PendingChange {
		None,
		Store,
		Remove,
	};
	Q_ENUM(PendingChange)

	explicit SecretField(QWidget* parent = nullptr);
	~SecretField() override;

	// re-reads the state and drops a pending change
	void setSecretProperty(const Property* property);

	void reset()
	{
		setSecretProperty(m_property);
	}

	State state() const
	{
		return m_state;
	}

	PendingChange pendingChange() const
	{
		return m_pendingChange;
	}

	// the key of the secret in the SecretStore; empty if the property is not registered
	QString secretKey() const;

	// the text shown for the current state (without a pending change)
	QString stateText() const;

	// what Change… and Remove do after the dialog or confirmation
	void setPendingSecret(Veyon::Crypto::SecureBuffer&& secret);
	void setPendingRemoval();

	// writes or removes the secret; true if there was nothing to do
	[[nodiscard]] bool applyPendingChange();

	QPushButton* changeButton() const
	{
		return m_changeButton;
	}

	QPushButton* removeButton() const
	{
		return m_removeButton;
	}

Q_SIGNALS:
	void pendingChangeChanged();

private:
	void changeSecret();
	void removeSecret();
	void updateState();
	void updateWidgets();
	void notifyConfigurationChanged();

	const Property* m_property = nullptr;
	State m_state = State::NotRegistered;
	PendingChange m_pendingChange = PendingChange::None;
	Veyon::Crypto::SecureBuffer m_pendingSecret;

	QLabel* m_stateLabel;
	QPushButton* m_changeButton;
	QPushButton* m_removeButton;
};

}
