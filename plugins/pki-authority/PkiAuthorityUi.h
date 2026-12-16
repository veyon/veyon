// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QMessageBox>
#include <QWidget>

#include "SecureBuffer.h"

class QLabel;
class QLineEdit;

// helpers of the configurator tabs and the trust setup wizard of the authority plugin
namespace PkiAuthorityUi {

// message boxes name files, computers and certificate subjects: never as rich text
QMessageBox::StandardButton message(QWidget* parent, QMessageBox::Icon icon, const QString& title, const QString& text,
									QMessageBox::StandardButtons buttons = QMessageBox::Ok);

// label colours of warnings and errors, readable with light and dark palettes
void setWarningStyle(QLabel* label, bool error = false);

// rich text link that switches to a tab (see ConnectionSecurityExtension::StatusRow::tab)
QString linkText(const QString& text);

}

// Passphrase and confirmation for CA key backups (09-ui.md §3.3): at least MinimumLength
// characters, with a strength hint from length and character classes.
class PassphraseWidget : public QWidget
{
	Q_OBJECT
public:
	static constexpr int MinimumLength = 12;

	explicit PassphraseWidget(QWidget* parent = nullptr);

	// both fields match and are long enough
	bool isAcceptable() const;

	// the passphrase as UTF-8 in a buffer that is wiped on destruction
	Veyon::Crypto::SecureBuffer passphrase() const;

	void clear();

	// test seam and screenshots
	void setPassphrase(const QString& passphrase);

	enum class Strength {
		TooShort,
		Weak,
		Fair,
		Strong,
	};
	static Strength strength(const QString& passphrase);

Q_SIGNALS:
	void changed();

private:
	void update();

	QLineEdit* m_passphrase;
	QLineEdit* m_confirmation;
	QLabel* m_hint;
};
