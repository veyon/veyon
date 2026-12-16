// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDialog>
#include <QHash>

#include "pki/TlsVerificationProbe.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QThread;
class ObjectDirectory;

// Dialog "Harden (require verified TLS)" (09-ui.md §4): tests whether the computers verify like
// Veyon Master with TLS/ClientMode=Required would verify them, then sets TLS/ServerMode and
// TLS/ClientMode to Required in the local configuration.
class HardenDialog : public QDialog
{
	Q_OBJECT
public:
	using Probe = std::function<TlsVerificationProbe::Result(const TlsPeerVerifier::Target& target, int port,
															 const TlsClientPolicy& policy, const std::atomic_bool* cancelled)>;
	// saves the configuration (after the modes have been set); false if it failed
	using ConfigurationSaver = std::function<bool()>;

	struct Dependencies
	{
		// CA host: the names of the issued certificates; otherwise the hosts of the directory
		std::optional<QStringList> issuedHostNames = std::nullopt;
		ObjectDirectory* directory = nullptr;
		bool privileged = false;
		Probe probe = {};
		// Q8: pending changes of other pages are applied first (after asking); false: cancelled
		std::function<bool()> applyPendingChanges = {};
		ConfigurationSaver saveConfiguration = {};
		// the configurator's "Save settings to file"; empty: no button
		std::function<void()> exportConfiguration = {};
	};

	HardenDialog(const Dependencies& dependencies, QWidget* parent = nullptr);
	~HardenDialog() override;

	QStringList targetHosts() const;
	void setTargetHosts(const QStringList& hosts);

	// starts the test of all target hosts
	void runTest();
	bool isTestRunning() const
	{
		return m_runningThreads > 0;
	}
	const QList<TlsVerificationProbe::Result>& results() const
	{
		return m_results;
	}
	QString summary() const;

	// hosts that were reached but not verified (Rejected, NoTls)
	QStringList unverifiedHosts() const;

	// sets both modes to Required and saves the configuration; true if saved
	bool applyRequiredModes();

	QTableWidget* resultTable() const
	{
		return m_resultTable;
	}
	QPushButton* testButton() const
	{
		return m_testButton;
	}
	QPushButton* applyButton() const
	{
		return m_applyButton;
	}

Q_SIGNALS:
	void testFinished();

protected:
	void reject() override;

private:
	void collectTargets();
	void addResult(int row, const TlsVerificationProbe::Result& result);
	void finishTest();
	void stopThreads();
	void updateButtons();

	Dependencies m_dependencies;
	QHash<QString, TlsPeerVerifier::Target> m_directoryTargets;
	QPlainTextEdit* m_targets;
	QTableWidget* m_resultTable;
	QLabel* m_summary;
	QLabel* m_credentialPolicy;
	QPushButton* m_testButton;
	QPushButton* m_applyButton;
	QList<TlsVerificationProbe::Result> m_results;
	QList<QThread*> m_threads;
	int m_runningThreads = 0;
	std::shared_ptr<std::atomic_bool> m_cancelled;
	bool m_tested = false;
};
