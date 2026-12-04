// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDialog>

#include <optional>

namespace Ui {
class PinEntryDialog;
}

// Adds an entry to TLS/PinnedFingerprints (09-ui.md §2.2): the computer the master connects to and
// the SPKI fingerprint of its key, both validated
class PinEntryDialog : public QDialog
{
	Q_OBJECT
public:
	explicit PinEntryDialog(const QString& computer, const QString& fingerprint, QWidget* parent = nullptr);
	~PinEntryDialog() override;

	// "<normalised host>=sha256:<64 lower-case hex>"
	QString pinEntry() const;

	// std::nullopt and an error message if the computer or the fingerprint is invalid
	[[nodiscard]] static std::optional<QString> pinEntry(const QString& computer, const QString& fingerprint,
														 QString* errorMessage = nullptr);

private:
	void validate();

	Ui::PinEntryDialog* ui;
};
