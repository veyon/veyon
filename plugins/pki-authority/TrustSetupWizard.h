// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QWizard>

#include "PkiAuthority.h"

#include <optional>

class PkiAuthorityPlugin;

// Wizard "Set up classroom trust" (09-ui.md §3): creates the certificate authority on this
// computer. The CA key and certificate exist in memory only until the backup has been written and
// verified (page Backup); page Create stores the CA, issues this computer's certificate, opens the
// enrollment window and saves the settings. A step failing after the CA was stored keeps the CA
// and offers Retry (Q1); the CA is never removed by the wizard.
class TrustSetupWizard : public QWizard
{
	Q_OBJECT
public:
	enum PageId {
		ScopePage,
		CaHostPage,
		BackupPage,
		EnrollmentPage,
		RolloutPage,
		CreatePage,
		DistributePage,
	};

	enum class Scope {
		Class,
		School,
		Authority,
	};

	enum class Step {
		CreateCa,
		LocalCertificate,
		OpenWindow,
		SaveSettings,
		Count
	};

	TrustSetupWizard(PkiAuthorityPlugin& plugin, QWidget* parent = nullptr);
	~TrustSetupWizard() override;

	PkiAuthorityPlugin& plugin()
	{
		return m_plugin;
	}

	// page Backup
	bool prepareCa();
	void discardPreparedCa();
	const std::optional<PkiAuthority::PreparedCa>& preparedCa() const
	{
		return m_preparedCa;
	}
	void setBackupVerifiedAt(std::optional<qint64> verifiedAt)
	{
		m_backupVerifiedAt = verifiedAt;
	}
	std::optional<qint64> backupVerifiedAt() const
	{
		return m_backupVerifiedAt;
	}

	// page Create: runs the steps from the first one not done yet; true if all are done
	bool runSteps();
	bool isStepDone(Step step) const
	{
		return m_stepsDone[int(step)];
	}
	// the CA of this wizard is stored (also if a later part of the step failed)
	bool isCaCreated() const
	{
		return m_caStored;
	}
	QString stepError() const
	{
		return m_stepError;
	}

	// page Distribute
	bool exportTrustBundle(const QString& fileName);
	bool isBundleExported() const
	{
		return m_bundleExported;
	}

	// the CA name without "Veyon CA " (CaParameters::name)
	QString caName() const;
	PkiState::Policy policy() const;
	bool useRecommendedModes() const;

	static QString nameWarning(const QString& enrollmentUrl);

Q_SIGNALS:
	void stepChanged(int step, bool done, const QString& error);

protected:
	void reject() override;

private:
	bool runStep(Step step);
	bool isPreparedCaStored();

	PkiAuthorityPlugin& m_plugin;
	std::optional<PkiAuthority::PreparedCa> m_preparedCa;
	std::optional<qint64> m_backupVerifiedAt;
	bool m_stepsDone[int(Step::Count)] = {};
	QString m_stepError;
	bool m_bundleExported = false;
	bool m_caStored = false;
};
