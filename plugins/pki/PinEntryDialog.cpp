// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QPushButton>

#include "PinEntryDialog.h"
#include "pki/TlsClientPolicy.h"
#include "pki/TlsPeerVerifier.h"

#include "ui_PinEntryDialog.h"


PinEntryDialog::PinEntryDialog(const QString& computer, const QString& fingerprint, QWidget* parent) :
	QDialog(parent),
	ui(new Ui::PinEntryDialog)
{
	ui->setupUi(this);

	ui->computer->setText(computer);
	ui->fingerprint->setText(fingerprint);

	connect(ui->computer, &QLineEdit::textChanged, this, &PinEntryDialog::validate);
	connect(ui->fingerprint, &QLineEdit::textChanged, this, &PinEntryDialog::validate);

	validate();
}



PinEntryDialog::~PinEntryDialog()
{
	delete ui;
}



QString PinEntryDialog::pinEntry() const
{
	return pinEntry(ui->computer->text(), ui->fingerprint->text()).value_or(QString{});
}



std::optional<QString> PinEntryDialog::pinEntry(const QString& computer, const QString& fingerprint, QString* errorMessage)
{
	const auto host = TlsPeerVerifier::normalizedHost(computer.trimmed());
	if (host.isEmpty())
	{
		if (errorMessage)
		{
			*errorMessage = tr("Please enter the DNS name or IP address of the computer.");
		}
		return std::nullopt;
	}

	const auto key = TlsClientPolicy::parseFingerprint(fingerprint.trimmed());
	if (key.has_value() == false)
	{
		if (errorMessage)
		{
			*errorMessage = tr("Please enter the key fingerprint as sha256: followed by 64 hexadecimal digits.");
		}
		return std::nullopt;
	}

	return host + QStringLiteral("=sha256:") + QString::fromLatin1(key->toHex());
}



void PinEntryDialog::validate()
{
	QString errorMessage;
	const auto valid = pinEntry(ui->computer->text(), ui->fingerprint->text(), &errorMessage).has_value();

	ui->validationLabel->setText(errorMessage);
	ui->validationLabel->setVisible(valid == false);
	ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(valid);
}
