// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDialog>
#include <QThreadPool>

#include "PinCollectModel.h"
#include "PinCollectTargets.h"

#include <atomic>
#include <memory>

class QPushButton;
class ObjectDirectory;

namespace Ui {
class PinCollectDialog;
}

// "Collect from computers…" of the configurator page "Connection security" (09-ui.md §2.2,
// 05-tls.md §5.5): probes the computers of the selected locations, the given computers and the
// addresses of network ranges with TLS and lets the administrator accept the collected keys as pins.
// Like `veyon-cli tls pins collect`: scanned hosts of the directory (non-authoritative addresses)
// are pinned only when given by name; keys found at addresses of network ranges are pinned for the
// host the master connects to, found by reverse DNS (PinCollectTargets::bindNetworkRangeEntry()).
class PinCollectDialog : public QDialog
{
	Q_OBJECT
public:
	static constexpr int MaximumParallelProbes = 16;
	static constexpr int HostProbeTimeout = 5000;
	static constexpr int NetworkRangeProbeTimeout = 1500;

	PinCollectDialog(ObjectDirectory* directory, const QList<TlsPin>& configuredPins, QWidget* parent = nullptr);
	~PinCollectDialog() override;

	// the checked rows, available after the dialog has been accepted
	QList<TlsPinCollector::Entry> acceptedEntries() const
	{
		return m_model.checkedEntries();
	}

	// classifies and shows the given probe results (also used to render documentation figures)
	void showResults(const QList<TlsPinCollector::Entry>& entries, int unansweredAddresses = 0);

	void setHosts(const QStringList& hosts);
	void setNetworkRanges(const QString& ranges);

private:
	void populateLocations();
	void scan();
	void addResult(int generation, TlsPinCollector::Entry entry, bool fromNetworkRange, const QString& reverseName);
	void updateAcceptButton();

	Ui::PinCollectDialog* ui;
	ObjectDirectory* m_directory;
	QList<TlsPin> m_configuredPins;
	PinCollectModel m_model;
	PinCollectTargets::NetworkRangeHosts m_networkRangeHosts;
	QPushButton* m_acceptButton;

	QThreadPool m_threadPool;
	std::shared_ptr<std::atomic_bool> m_cancelled;
	int m_generation = 0;
	int m_pendingProbes = 0;
	int m_totalProbes = 0;
	int m_unansweredAddresses = 0;
	QList<TlsPinCollector::Entry> m_entries;
};
