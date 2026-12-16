// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QHostAddress>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>

#include "HardenDialog.h"
#include "ObjectDirectory.h"
#include "VeyonConfiguration.h"
#include "pki/TlsConfiguration.h"
#include "pki/TlsPinCollector.h"

namespace {

QMessageBox::StandardButton showHardenMessage(QWidget* parent, QMessageBox::Icon icon, const QString& title,
											  const QString& text, QMessageBox::StandardButtons buttons = QMessageBox::Ok)
{
	QMessageBox messageBox(icon, title, text, buttons, parent);
	messageBox.setTextFormat(Qt::PlainText);
	return QMessageBox::StandardButton(messageBox.exec());
}

enum class ResultColumn {
	Computer,
	Result,
	Count
};

// shared by the worker threads of one test
struct ProbeJob
{
	QList<TlsPeerVerifier::Target> targets;
	int port = 0;
	TlsClientPolicy policy;
	HardenDialog::Probe probe;
	std::shared_ptr<std::atomic_bool> cancelled;
	std::atomic_int next{0};
};

}



HardenDialog::HardenDialog(const Dependencies& dependencies, QWidget* parent) :
	QDialog(parent),
	m_dependencies(dependencies),
	m_targets(new QPlainTextEdit(this)),
	m_resultTable(new QTableWidget(0, int(ResultColumn::Count), this)),
	m_summary(new QLabel(this)),
	m_credentialPolicy(new QLabel(this)),
	m_testButton(new QPushButton(tr("Test connections"), this)),
	m_applyButton(new QPushButton(tr("Require verified TLS"), this)),
	m_cancelled(std::make_shared<std::atomic_bool>(false))
{
	setObjectName(QStringLiteral("HardenDialog"));
	setWindowTitle(tr("Harden (require verified TLS)"));
	resize(720, 600);

	if (m_dependencies.probe == nullptr)
	{
		m_dependencies.probe = [](const TlsPeerVerifier::Target& target, int port, const TlsClientPolicy& policy,
								  const std::atomic_bool* cancelled) {
			return TlsVerificationProbe::probe(target, port, policy, TlsVerificationProbe::DefaultTimeout, cancelled);
		};
	}

	auto introduction = new QLabel(tr("Tests whether Veyon Master can verify the computers once only verified TLS "
									  "connections are allowed. No logon data is sent. One computer per line:"),
								   this);
	introduction->setWordWrap(true);

	m_targets->setObjectName(QStringLiteral("targetsEdit"));
	m_targets->setMaximumHeight(120);
	m_testButton->setObjectName(QStringLiteral("testButton"));
	m_applyButton->setObjectName(QStringLiteral("applyButton"));
	m_summary->setObjectName(QStringLiteral("summaryLabel"));
	m_summary->setTextFormat(Qt::PlainText);

	m_resultTable->setHorizontalHeaderLabels({tr("Computer"), tr("Result")});
	m_resultTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_resultTable->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_resultTable->verticalHeader()->hide();
	m_resultTable->horizontalHeader()->setSectionResizeMode(int(ResultColumn::Computer), QHeaderView::ResizeToContents);
	m_resultTable->horizontalHeader()->setStretchLastSection(true);

	// the credential rule stays unchanged: with a CA or pins, Auto already means "never to
	// unverified computers" (design §5)
	const auto credentialPolicy = TlsConfiguration::credentialPolicy(VeyonCore::config());
	m_credentialPolicy->setWordWrap(true);
	m_credentialPolicy->setText(
		tr("Logon data over unverified connections: %1 (unchanged).")
			.arg(credentialPolicy == VeyonCore::TlsCredentialPolicy::Never ?
					 tr("never") :
					 (credentialPolicy == VeyonCore::TlsCredentialPolicy::Always ? tr("always (insecure)") :
																				   tr("automatic"))));

	auto note = new QLabel(tr("Requiring TLS for incoming connections locks out Veyon Master 4.11, which only "
							  "connects without TLS. Harden once the last Veyon Master 4.11 has been updated."),
						   this);
	note->setWordWrap(true);

	auto buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
	buttons->addButton(m_applyButton, QDialogButtonBox::ActionRole);

	auto testLayout = new QHBoxLayout;
	testLayout->addWidget(m_testButton);
	testLayout->addWidget(m_summary, 1);

	auto layout = new QVBoxLayout(this);
	layout->addWidget(introduction);
	layout->addWidget(m_targets);
	layout->addLayout(testLayout);
	layout->addWidget(m_resultTable, 1);
	layout->addWidget(m_credentialPolicy);
	layout->addWidget(note);
	layout->addWidget(buttons);

	connect(buttons, &QDialogButtonBox::rejected, this, &HardenDialog::reject);
	connect(m_testButton, &QPushButton::clicked, this, &HardenDialog::runTest);
	connect(m_applyButton, &QPushButton::clicked, this, [this]() {
		if (applyRequiredModes())
		{
			accept();
		}
	});
	connect(m_targets, &QPlainTextEdit::textChanged, this, [this]() {
		m_tested = false;
		updateButtons();
	});

	collectTargets();
	updateButtons();
}



HardenDialog::~HardenDialog()
{
	stopThreads();
}



QStringList HardenDialog::targetHosts() const
{
	QStringList hosts;
	const auto lines = m_targets->toPlainText().split(QLatin1Char('\n'));
	for (const auto& line : lines)
	{
		const auto host = line.trimmed();
		if (host.isEmpty() == false && hosts.contains(host) == false)
		{
			hosts.append(host);
		}
	}
	return hosts;
}



void HardenDialog::setTargetHosts(const QStringList& hosts)
{
	m_targets->setPlainText(hosts.join(QLatin1Char('\n')));
}



void HardenDialog::runTest()
{
	if (isTestRunning())
	{
		return;
	}

	stopThreads();

	auto job = std::make_shared<ProbeJob>();
	const auto hosts = targetHosts();
	for (const auto& host : hosts)
	{
		job->targets.append(m_directoryTargets.value(host, TlsPeerVerifier::Target{host}));
	}
	job->port = VeyonCore::config().veyonServerPort();
	job->policy = TlsVerificationProbe::requiredPolicy(VeyonCore::config());
	job->probe = m_dependencies.probe;
	m_cancelled = std::make_shared<std::atomic_bool>(false);
	job->cancelled = m_cancelled;

	// the results belong to the list shown: no edits while the test runs
	m_targets->setReadOnly(true);
	m_results.clear();
	m_resultTable->setRowCount(int(hosts.size()));
	for (int row = 0; row < hosts.size(); ++row)
	{
		m_results.append({hosts.at(row)});
		m_resultTable->setItem(row, int(ResultColumn::Computer), new QTableWidgetItem(TlsPinCollector::printable(hosts.at(row))));
		m_resultTable->setItem(row, int(ResultColumn::Result), new QTableWidgetItem(tr("testing…")));
	}

	m_tested = false;
	if (hosts.isEmpty())
	{
		finishTest();
		return;
	}

	const auto threadCount = std::min(int(hosts.size()), int(TlsVerificationProbe::MaximumParallelProbes));
	for (int i = 0; i < threadCount; ++i)
	{
		auto thread = QThread::create([this, job]() {
			for (int row = job->next++; row < job->targets.size() && *job->cancelled == false; row = job->next++)
			{
				const auto result = job->probe(job->targets.at(row), job->port, job->policy, job->cancelled.get());
				QMetaObject::invokeMethod(this, [this, row, result]() { addResult(row, result); }, Qt::QueuedConnection);
			}
		});
		connect(thread, &QThread::finished, this, [this]() {
			// after stopThreads() (dialog closed) the counter is 0 already
			if (m_runningThreads > 0 && --m_runningThreads == 0)
			{
				finishTest();
			}
		});
		m_threads.append(thread);
		++m_runningThreads;
		thread->start();
	}

	updateButtons();
}



QString HardenDialog::summary() const
{
	const auto verified = std::count_if(m_results.cbegin(), m_results.cend(), [](const TlsVerificationProbe::Result& result) {
		return result.state == TlsVerificationProbe::State::Verified;
	});
	const auto unreachable = std::count_if(m_results.cbegin(), m_results.cend(), [](const TlsVerificationProbe::Result& result) {
		return result.state == TlsVerificationProbe::State::Unreachable;
	});

	auto text = tr("%1 of %2 computers verified").arg(verified).arg(m_results.size());
	if (unreachable > 0)
	{
		text += QStringLiteral(" (%1)").arg(tr("%n not reachable", "", int(unreachable)));
	}
	return text;
}



QStringList HardenDialog::unverifiedHosts() const
{
	QStringList hosts;
	for (const auto& result : m_results)
	{
		if (result.state == TlsVerificationProbe::State::Rejected || result.state == TlsVerificationProbe::State::NoTls ||
			result.state == TlsVerificationProbe::State::TimedOut)
		{
			hosts.append(QStringLiteral("%1: %2").arg(TlsPinCollector::printable(result.host), result.message));
		}
	}
	return hosts;
}



bool HardenDialog::applyRequiredModes()
{
	if (m_dependencies.privileged == false || m_tested == false)
	{
		return false;
	}

	// Q9: unreachable computers only count in the summary
	const auto unverified = unverifiedHosts();
	if (unverified.isEmpty() == false &&
		showHardenMessage(this, QMessageBox::Warning, windowTitle(),
						  tr("These computers were reached but not verified. Veyon Master won't connect to them "
							 "after hardening:\n\n%1\n\nRequire verified TLS anyway?")
							  .arg(unverified.join(QLatin1Char('\n'))),
						  QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
	{
		return false;
	}

	if (m_dependencies.applyPendingChanges && m_dependencies.applyPendingChanges() == false)
	{
		return false;
	}

	auto& configuration = VeyonCore::config();
	configuration.setTlsServerMode(VeyonCore::TlsServerMode::Required);
	configuration.setTlsClientMode(VeyonCore::TlsClientMode::Required);

	if (m_dependencies.saveConfiguration && m_dependencies.saveConfiguration() == false)
	{
		return false;
	}

	QMessageBox messageBox(QMessageBox::Information, windowTitle(),
						   tr("This computer now only accepts and makes verified TLS connections. Distribute the "
							  "configuration (export, group policy or software distribution) so that it takes "
							  "effect on the other computers."),
						   QMessageBox::Ok, this);
	messageBox.setTextFormat(Qt::PlainText);
	QPushButton* exportButton = nullptr;
	if (m_dependencies.exportConfiguration)
	{
		exportButton = messageBox.addButton(tr("Export configuration…"), QMessageBox::ActionRole);
	}
	messageBox.exec();
	if (exportButton && messageBox.clickedButton() == exportButton)
	{
		m_dependencies.exportConfiguration();
	}

	return true;
}



void HardenDialog::reject()
{
	stopThreads();

	QDialog::reject();
}



void HardenDialog::collectTargets()
{
	if (m_dependencies.issuedHostNames.has_value())
	{
		setTargetHosts(*m_dependencies.issuedHostNames);
		return;
	}

	if (m_dependencies.directory == nullptr)
	{
		return;
	}

	// 05-tls.md §5.7: hosts a directory only found are identified by their certificates, the test
	// can't tell which computer it reached
	if (m_dependencies.directory->addressesAreAuthoritative() == false)
	{
		m_summary->setText(tr("The directory doesn't know the addresses of the computers; enter them manually."));
		return;
	}

	const auto hosts = m_dependencies.directory->queryObjects(DirectoryObject::Type::Host, DirectoryObject::Attribute::None, {});
	QStringList names;
	for (const auto& host : hosts)
	{
		// the target Veyon Master connects to (ComputerController): the directory's address and, for
		// an IP address, the DNS name the directory declares for the computer, never its display name
		const auto name = host.hostAddress().trimmed();
		if (name.isEmpty() || names.contains(name))
		{
			continue;
		}
		TlsPeerVerifier::Target target{name};
		if (QHostAddress(name).isNull() == false)
		{
			target.directoryHostName = host.dnsHostName();
		}
		m_directoryTargets.insert(name, target);
		names.append(name);
	}

	setTargetHosts(names);
}



void HardenDialog::addResult(int row, const TlsVerificationProbe::Result& result)
{
	if (row < 0 || row >= m_results.size())
	{
		return;
	}

	auto& stored = m_results[row];
	const auto host = stored.host;
	stored = result;
	stored.host = host;

	auto text = TlsVerificationProbe::stateName(result.state);
	if (result.message.isEmpty() == false && result.state != TlsVerificationProbe::State::Verified)
	{
		text += QStringLiteral(" – ") + result.message;
	}

	auto item = new QTableWidgetItem(text);
	switch (result.state)
	{
	case TlsVerificationProbe::State::Verified: item->setForeground(QColor(0x2e, 0x7d, 0x32)); break;
	case TlsVerificationProbe::State::Rejected:
	case TlsVerificationProbe::State::NoTls:
	case TlsVerificationProbe::State::TimedOut: item->setForeground(QColor(0xc6, 0x28, 0x28)); break;
	case TlsVerificationProbe::State::Unreachable: item->setForeground(QColor(0x75, 0x75, 0x75)); break;
	}
	m_resultTable->setItem(row, int(ResultColumn::Result), item);
	m_summary->setText(summary());
}



void HardenDialog::finishTest()
{
	// results of the threads are queued before their finished signal
	m_tested = *m_cancelled == false;
	m_targets->setReadOnly(false);
	m_summary->setText(summary());
	updateButtons();
	Q_EMIT testFinished();
}



void HardenDialog::stopThreads()
{
	*m_cancelled = true;
	for (auto thread : std::as_const(m_threads))
	{
		thread->wait();
		delete thread;
	}
	m_threads.clear();
	m_runningThreads = 0;
}



void HardenDialog::updateButtons()
{
	m_testButton->setEnabled(isTestRunning() == false);
	m_applyButton->setEnabled(m_dependencies.privileged && m_tested && isTestRunning() == false &&
							  m_results.isEmpty() == false);
}
