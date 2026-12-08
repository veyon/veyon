// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHeaderView>
#include <QHostInfo>
#include <QMessageBox>
#include <QPushButton>

#include "ObjectDirectory.h"
#include "PinCollectDialog.h"
#include "PinCollectTargets.h"
#include "VeyonConfiguration.h"

#include "ui_PinCollectDialog.h"


PinCollectDialog::PinCollectDialog(ObjectDirectory* directory, const QList<TlsPin>& configuredPins, QWidget* parent) :
	QDialog(parent),
	ui(new Ui::PinCollectDialog),
	m_directory(directory),
	m_configuredPins(configuredPins),
	m_model(this),
	m_cancelled(std::make_shared<std::atomic_bool>(false))
{
	ui->setupUi(this);

	m_acceptButton = ui->buttonBox->addButton(tr("Accept selected"), QDialogButtonBox::AcceptRole);
	m_acceptButton->setEnabled(false);
	connect(ui->buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);

	ui->resultsView->setModel(&m_model);
	ui->resultsView->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	ui->resultsView->horizontalHeader()->setStretchLastSection(true);
	ui->changedKeysLabel->setVisible(false);
	ui->progressLabel->setVisible(false);

	m_threadPool.setMaxThreadCount(MaximumParallelProbes);

	connect(ui->scanButton, &QPushButton::clicked, this, &PinCollectDialog::scan);
	connect(&m_model, &PinCollectModel::checkedEntriesChanged, this, &PinCollectDialog::updateAcceptButton);

	populateLocations();
}



PinCollectDialog::~PinCollectDialog()
{
	// queued probes are dropped, running ones end within TlsPinCollector::CancelCheckInterval (a reverse
	// DNS lookup that is already running still completes); their results are dropped
	*m_cancelled = true;
	m_threadPool.clear();
	m_threadPool.waitForDone();

	delete ui;
}



void PinCollectDialog::showResults(const QList<TlsPinCollector::Entry>& entries, int unansweredAddresses)
{
	auto classifiedEntries = entries;
	TlsPinCollector::classify(classifiedEntries, m_configuredPins);
	m_model.setEntries(classifiedEntries);

	const auto changedKeys = std::count_if(classifiedEntries.cbegin(), classifiedEntries.cend(), [](const TlsPinCollector::Entry& entry) {
		return entry.state == TlsPinCollector::State::Differs;
	});
	ui->changedKeysLabel->setText(QStringLiteral("<b>%1</b> %2")
									  .arg(tr("%n computer(s) with a changed key.", "", int(changedKeys)).toHtmlEscaped(),
										   PinCollectModel::changedKeyWarning().toHtmlEscaped()));
	ui->changedKeysLabel->setVisible(changedKeys > 0);

	ui->progressLabel->setText(unansweredAddresses > 0 ?
								   tr("%n computer(s) found, %1 address(es) of the network ranges did not answer.", "",
									  int(classifiedEntries.size()))
									   .arg(unansweredAddresses) :
								   tr("%n computer(s) found.", "", int(classifiedEntries.size())));
	ui->progressLabel->setVisible(true);

	updateAcceptButton();
}



void PinCollectDialog::setHosts(const QStringList& hosts)
{
	ui->hostsEdit->setPlainText(hosts.join(QLatin1Char('\n')));
}



void PinCollectDialog::setNetworkRanges(const QString& ranges)
{
	ui->networkRangesEdit->setText(ranges);
}



void PinCollectDialog::populateLocations()
{
	if (m_directory == nullptr)
	{
		ui->locationsList->setEnabled(false);
		return;
	}

	auto locations = m_directory->queryObjects(DirectoryObject::Type::Location, DirectoryObject::Attribute::None, {});
	std::sort(locations.begin(), locations.end(), [](const DirectoryObject& first, const DirectoryObject& second) {
		return first.name().compare(second.name(), Qt::CaseInsensitive) < 0;
	});

	for (const auto& location : std::as_const(locations))
	{
		auto item = new QListWidgetItem(location.name(), ui->locationsList);
		item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
		item->setCheckState(Qt::Unchecked);
	}

	ui->locationsList->setEnabled(locations.isEmpty() == false);
}



void PinCollectDialog::scan()
{
	QStringList names;
	for (int row = 0; row < ui->locationsList->count(); ++row)
	{
		const auto item = ui->locationsList->item(row);
		if (item->checkState() == Qt::Checked)
		{
			names.append(item->text());
		}
	}

	const auto hosts = ui->hostsEdit->toPlainText().split(QLatin1Char('\n'));
	for (const auto& host : hosts)
	{
		if (host.trimmed().isEmpty() == false)
		{
			names.append(host.trimmed());
		}
	}

	QString errorMessage;
	const auto rangeAddresses = PinCollectTargets::networkRangesAddresses(ui->networkRangesEdit->text(), &errorMessage);
	if (rangeAddresses.has_value() == false)
	{
		// quotes the entered ranges
		QMessageBox messageBox(QMessageBox::Critical, windowTitle(), errorMessage, QMessageBox::Ok, this);
		messageBox.setTextFormat(Qt::PlainText);
		messageBox.exec();
		return;
	}

	auto targets = PinCollectTargets::resolve(m_directory, names);
	if (rangeAddresses->isEmpty() == false)
	{
		m_networkRangeHosts = PinCollectTargets::networkRangeHosts(m_directory);
	}
	QList<TlsPinCollector::Target> rangeTargets;
	for (const auto& address : *rangeAddresses)
	{
		// bound to a name after the probe (bindNetworkRangeEntry())
		rangeTargets.append({address});
	}
	targets.append(rangeTargets);
	targets = TlsPinCollector::uniqueTargets(targets);

	if (targets.isEmpty())
	{
		QMessageBox::information(this, windowTitle(), tr("Please select locations, enter computers or network ranges."));
		return;
	}

	// results of an earlier scan still running are dropped
	*m_cancelled = true;
	m_cancelled = std::make_shared<std::atomic_bool>(false);
	++m_generation;
	m_entries.clear();
	m_unansweredAddresses = 0;
	m_totalProbes = int(targets.size());
	m_pendingProbes = m_totalProbes;
	m_model.setEntries({});

	ui->scanButton->setEnabled(false);
	ui->changedKeysLabel->setVisible(false);
	ui->progressLabel->setText(tr("Connecting to %n computer(s)…", "", m_totalProbes));
	ui->progressLabel->setVisible(true);

	const auto port = VeyonCore::config().veyonServerPort();
	for (const auto& target : std::as_const(targets))
	{
		const auto fromNetworkRange = target.explicitlyListed && rangeAddresses->contains(target.host) &&
			names.contains(target.host) == false;
		const auto timeout = fromNetworkRange ? NetworkRangeProbeTimeout : HostProbeTimeout;
		const auto generation = m_generation;
		const auto cancelled = m_cancelled;
		m_threadPool.start([this, target, port, timeout, generation, cancelled, fromNetworkRange]() {
			if (*cancelled)
			{
				return;
			}
			auto entry = TlsPinCollector::probe(target.host, port, timeout, cancelled.get());
			if (target.addressIsAuthoritative == false)
			{
				// pins of scanned hosts are bound to the name the administrator gave (05-tls.md §5.7)
				TlsPinCollector::bindToCertificateName(entry, target.expectedName, target.directoryName);
			}
			QString reverseName;
			if (fromNetworkRange && entry.spkiSha256.isEmpty() == false && *cancelled == false)
			{
				// the master connects by name, not by the address found in the range (05-tls.md §5.5)
				const auto hostName = QHostInfo::fromName(target.host).hostName();
				// forward-confirmed only: a reverse DNS answer alone may be stale or forged
				if (hostName != target.host &&
					QHostInfo::fromName(hostName).addresses().contains(QHostAddress(target.host)))
				{
					reverseName = hostName;
				}
			}
			if (*cancelled == false)
			{
				QMetaObject::invokeMethod(
					this,
					[this, generation, entry, fromNetworkRange, reverseName]() {
						addResult(generation, entry, fromNetworkRange, reverseName);
					},
					Qt::QueuedConnection);
			}
		});
	}
}



void PinCollectDialog::addResult(int generation, TlsPinCollector::Entry entry, bool fromNetworkRange,
								 const QString& reverseName)
{
	if (generation != m_generation)
	{
		return;
	}

	if (fromNetworkRange)
	{
		// the directory is used in the GUI thread only
		PinCollectTargets::bindNetworkRangeEntry(m_networkRangeHosts, entry, reverseName);
	}

	// addresses of network ranges without a Veyon Server are not listed
	if (fromNetworkRange && entry.state == TlsPinCollector::State::Unreachable)
	{
		++m_unansweredAddresses;
	}
	else
	{
		m_entries.append(entry);
	}

	--m_pendingProbes;
	if (m_pendingProbes > 0)
	{
		ui->progressLabel->setText(tr("Connecting to computers… %1 of %2 done").arg(m_totalProbes - m_pendingProbes).arg(m_totalProbes));
		return;
	}

	ui->scanButton->setEnabled(true);
	showResults(m_entries, m_unansweredAddresses);
}



void PinCollectDialog::updateAcceptButton()
{
	m_acceptButton->setEnabled(m_model.checkedEntries().isEmpty() == false);
}
