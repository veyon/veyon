// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>

#include "PkiAuthorityUi.h"



QMessageBox::StandardButton PkiAuthorityUi::message(QWidget* parent, QMessageBox::Icon icon, const QString& title,
													const QString& text, QMessageBox::StandardButtons buttons)
{
	QMessageBox messageBox(icon, title, text, buttons, parent);
	messageBox.setTextFormat(Qt::PlainText);
	return QMessageBox::StandardButton(messageBox.exec());
}



void PkiAuthorityUi::setWarningStyle(QLabel* label, bool error)
{
	const auto isDark = label->palette().color(QPalette::Window).lightness() < 128;
	const auto styleSheet = error ? QStringLiteral("QLabel { color: %1; font-weight: bold; }")
										.arg(isDark ? QStringLiteral("#ff6e6e") : QStringLiteral("#c62828")) :
									QStringLiteral("QLabel { color: %1; }")
										.arg(isDark ? QStringLiteral("#ffb74d") : QStringLiteral("#b35c00"));
	// periodic updates: an unchanged style sheet doesn't repolish the label
	if (label->styleSheet() != styleSheet)
	{
		label->setStyleSheet(styleSheet);
	}
}



QString PkiAuthorityUi::linkText(const QString& text)
{
	return QStringLiteral("<a href=\"#\">%1</a>").arg(text.toHtmlEscaped());
}



PassphraseWidget::PassphraseWidget(QWidget* parent) :
	QWidget(parent),
	m_passphrase(new QLineEdit(this)),
	m_confirmation(new QLineEdit(this)),
	m_hint(new QLabel(this))
{
	for (auto lineEdit : {m_passphrase, m_confirmation})
	{
		lineEdit->setEchoMode(QLineEdit::Password);
		lineEdit->setAttribute(Qt::WA_InputMethodEnabled, false);
		connect(lineEdit, &QLineEdit::textChanged, this, &PassphraseWidget::update);
	}
	m_passphrase->setObjectName(QStringLiteral("passphrase"));
	m_confirmation->setObjectName(QStringLiteral("passphraseConfirmation"));

	auto layout = new QFormLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addRow(tr("Passphrase"), m_passphrase);
	layout->addRow(tr("Confirmation"), m_confirmation);
	layout->addRow(QString{}, m_hint);

	update();
}



bool PassphraseWidget::isAcceptable() const
{
	return strength(m_passphrase->text()) != Strength::TooShort && m_passphrase->text() == m_confirmation->text();
}



Veyon::Crypto::SecureBuffer PassphraseWidget::passphrase() const
{
	auto utf8 = m_passphrase->text().toUtf8();
	auto buffer = Veyon::Crypto::SecureBuffer::fromByteArray(utf8);
	utf8.fill(0);
	return buffer;
}



void PassphraseWidget::clear()
{
	m_passphrase->clear();
	m_confirmation->clear();
}



void PassphraseWidget::setPassphrase(const QString& passphrase)
{
	m_passphrase->setText(passphrase);
	m_confirmation->setText(passphrase);
}



PassphraseWidget::Strength PassphraseWidget::strength(const QString& passphrase)
{
	if (passphrase.size() < MinimumLength)
	{
		return Strength::TooShort;
	}

	bool lower = false;
	bool upper = false;
	bool digit = false;
	bool other = false;
	for (const auto character : passphrase)
	{
		lower |= character.isLower();
		upper |= character.isUpper();
		digit |= character.isDigit();
		other |= (character.isLetterOrNumber() == false);
	}
	const auto classes = int(lower) + int(upper) + int(digit) + int(other);

	// long passphrases (several words) are strong with few character classes
	if (passphrase.size() >= 20 || (passphrase.size() >= 16 && classes >= 3))
	{
		return Strength::Strong;
	}
	return classes >= 3 ? Strength::Fair : Strength::Weak;
}



void PassphraseWidget::update()
{
	const auto text = m_passphrase->text();
	auto error = false;
	switch (strength(text))
	{
	case Strength::TooShort:
		m_hint->setText(tr("At least %n characters", "", MinimumLength));
		error = text.isEmpty() == false;
		break;
	case Strength::Weak: m_hint->setText(tr("Weak – use a longer passphrase, e.g. several words")); break;
	case Strength::Fair: m_hint->setText(tr("Fair – a longer passphrase is stronger")); break;
	case Strength::Strong: m_hint->setText(tr("Strong")); break;
	}

	if (strength(text) != Strength::TooShort && m_confirmation->text().isEmpty() == false &&
		m_confirmation->text() != text)
	{
		m_hint->setText(tr("The passphrases differ."));
		error = true;
	}

	if (error || strength(text) == Strength::Weak)
	{
		PkiAuthorityUi::setWarningStyle(m_hint, error);
	}
	else
	{
		m_hint->setStyleSheet({});
	}

	Q_EMIT changed();
}
