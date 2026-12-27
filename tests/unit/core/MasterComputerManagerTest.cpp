// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QHostInfo>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeView>
#include <QtTest>

#include "ComputerManager.h"
#include "ComputerSelectPanel.h"
#include "Configuration/JsonStore.h"
#include "DirectoryBrokerClient.h"
#include "DirectoryObjectModel.h"
#include "ModalDriver.h"
#include "RemoteObjectDirectory.h"
#include "UserConfiguration.h"
#include "VeyonConfiguration.h"

#include <memory>

using namespace DirectoryBrokerProtocol;
using Reply = DirectoryBrokerMessage::Reply;


// directory broker which answers after a delay, as the directory service does through the session server
class DelayedBrokerClient : public QObject, public DirectoryBrokerClient
{
public:
	static constexpr int LocationCount = 3;
	static constexpr int HostsPerLocation = 2;
	static constexpr int LocalComputerLocation = 1;

	explicit DelayedBrokerClient(bool withLocalComputer) :
		m_withLocalComputer(withLocalComputer)
	{
	}

	static DirectoryObject location(int index)
	{
		return DirectoryObject(DirectoryObject::Type::Location, QStringLiteral("Room %1").arg(index), {}, {},
							   QStringLiteral("ou=room%1").arg(index));
	}

	static DirectoryObject host(int locationIndex, int hostIndex)
	{
		const auto name = QStringLiteral("pc%1-%2").arg(locationIndex).arg(hostIndex);
		return DirectoryObject(DirectoryObject::Type::Host, name, name + QStringLiteral(".example.org"), {},
							   QStringLiteral("cn=%1,ou=room%2").arg(name).arg(locationIndex), {}, location(locationIndex).uid());
	}

	static DirectoryObject localComputer()
	{
		return DirectoryObject(DirectoryObject::Type::Host, QStringLiteral("local"), QHostInfo::localHostName().toUpper(), {},
							   QStringLiteral("cn=local,ou=room%1").arg(LocalComputerLocation), {},
							   location(LocalComputerLocation).uid());
	}

	Reply request(const QString& command, const QVariantMap& arguments) override
	{
		Q_UNUSED(command)
		Q_UNUSED(arguments)
		return DirectoryBrokerMessage::error(0, Error::Unavailable);
	}

	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler) override
	{
		auto replyDelay = delay;
		auto reply = DirectoryBrokerMessage::error(0, Error::BadRequest);

		if (available == false)
		{
			reply = DirectoryBrokerMessage::error(0, Error::Unavailable, QStringLiteral("broker down"));
		}
		else if (command == Command::DirectoryUpdate)
		{
			QVariantList objects;
			for (int index = 0; index < LocationCount; ++index)
			{
				objects.append(DirectoryBrokerMessage::objectToVariant(location(index)));
			}
			reply = {0, command, {{Key::Objects, objects}, {Key::Generation, 1}}};
		}
		else if (command == Command::DirectoryFetchObjects)
		{
			for (int locationIndex = 0; locationIndex < LocationCount; ++locationIndex)
			{
				if (arguments.value(Key::ObjectUid).toString() != location(locationIndex).uid().toString())
				{
					continue;
				}

				if (locationIndex == LocalComputerLocation)
				{
					replyDelay = localComputerLocationDelay;
					if (localComputerLocationFailures > 0)
					{
						--localComputerLocationFailures;
						reply = DirectoryBrokerMessage::error(0, Error::Timeout);
						break;
					}
				}

				QVariantList objects;
				for (int hostIndex = 0; hostIndex < HostsPerLocation; ++hostIndex)
				{
					objects.append(DirectoryBrokerMessage::objectToVariant(host(locationIndex, hostIndex)));
				}
				if (locationIndex == LocalComputerLocation && m_withLocalComputer)
				{
					objects.append(DirectoryBrokerMessage::objectToVariant(localComputer()));
				}
				reply = {0, command, {{Key::Objects, objects}}};
			}
		}

		QTimer::singleShot(replyDelay, this, [handler, reply]() { handler(reply); });
	}

	bool available = true;
	int delay = 50;
	int localComputerLocationDelay = 50;
	int localComputerLocationFailures = 0;

private:
	const bool m_withLocalComputer;
};



// directory which has all its objects at once, like the builtin directory
class ImmediateDirectory : public ObjectDirectory
{
public:
	explicit ImmediateDirectory(bool withLocalComputer) :
		ObjectDirectory(nullptr),
		m_withLocalComputer(withLocalComputer)
	{
	}

	void update() override
	{
		for (int locationIndex = 0; locationIndex < DelayedBrokerClient::LocationCount; ++locationIndex)
		{
			const auto location = DelayedBrokerClient::location(locationIndex);
			addOrUpdateObject(location, rootObject());
			for (int hostIndex = 0; hostIndex < DelayedBrokerClient::HostsPerLocation; ++hostIndex)
			{
				addOrUpdateObject(DelayedBrokerClient::host(locationIndex, hostIndex), location);
			}
			if (locationIndex == DelayedBrokerClient::LocalComputerLocation && m_withLocalComputer)
			{
				addOrUpdateObject(DelayedBrokerClient::localComputer(), location);
			}
			setObjectPopulated(location);
		}
	}

private:
	const bool m_withLocalComputer;
};



// location of the own computer in the master: current location only, automatic selection
class MasterComputerManagerTest : public QObject
{
	Q_OBJECT
private:
	static constexpr int Timeout = 10000;

	QTemporaryDir m_temporaryDirectory;
	VeyonCore* m_core = nullptr;
	std::unique_ptr<Configuration::JsonStore> m_userConfigurationStore;
	std::unique_ptr<UserConfiguration> m_userConfiguration;

	static QStringList rows(const QAbstractItemModel* model, const QModelIndex& parent = {})
	{
		QStringList names;
		for (int row = 0; row < model->rowCount(parent); ++row)
		{
			names.append(model->data(model->index(row, 0, parent), DirectoryObjectModel::NameRole).toString());
		}
		return names;
	}

	static QStringList names(const ComputerList& computers)
	{
		QStringList computerNames;
		for (const auto& computer : computers)
		{
			computerNames.append(computer.displayName());
		}
		computerNames.sort();
		return computerNames;
	}

	static QString localComputerLocation()
	{
		return DelayedBrokerClient::location(DelayedBrokerClient::LocalComputerLocation).name();
	}

	static QStringList computersAtLocalComputerLocation()
	{
		return {QStringLiteral("local"), QStringLiteral("pc1-0"), QStringLiteral("pc1-1")};
	}

	static bool isBusyOrErrorLabelOnly(const QAbstractItemModel* model)
	{
		return model->rowCount() == 1 &&
			model->data(model->index(0, 0), DirectoryObjectModel::TypeRole).value<DirectoryObject::Type>() == DirectoryObject::Type::Label;
	}

private Q_SLOTS:
	void initTestCase()
	{
		QVERIFY(m_temporaryDirectory.isValid());
		// never read or write a real configuration
		QSettings::setPath(QSettings::NativeFormat, QSettings::SystemScope, m_temporaryDirectory.filePath(QStringLiteral("system")));
		QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_temporaryDirectory.filePath(QStringLiteral("user")));

		m_core = new VeyonCore(QCoreApplication::instance(), VeyonCore::Component::CLI, QStringLiteral("MasterComputerManagerTest"),
							   VeyonCore::InitializationFlags(VeyonCore::InitializationFlag::Plugins) |
								   VeyonCore::InitializationFlag::Managers | VeyonCore::InitializationFlag::Features |
								   VeyonCore::InitializationFlag::LegacyCrypto);

		QVERIFY(QHostInfo::localHostName().isEmpty() == false);
	}

	void cleanupTestCase()
	{
		m_userConfiguration.reset();
		delete m_core;
	}

	void init()
	{
		VeyonCore::config().setShowCurrentLocationOnly(false);
		VeyonCore::config().setAutoSelectCurrentLocation(false);
		m_userConfigurationStore = std::make_unique<Configuration::JsonStore>(Configuration::Store::Scope::User,
																			  m_temporaryDirectory.filePath(QStringLiteral("user.json")));
		m_userConfiguration = std::make_unique<UserConfiguration>(m_userConfigurationStore.get());
	}

	// the directory answers after the computer manager has been created
	void currentLocationOnlyWithRemoteDirectory()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory directory(client, nullptr);

		// no message while the directory is connecting or its locations are still being fetched
		ModalDriver modalDriver({});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
		QVERIFY(isBusyOrErrorLabelOnly(model));

		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{localComputerLocation()}; }, Timeout));
		QCOMPARE(rows(model, model->index(0, 0)).size(), DelayedBrokerClient::HostsPerLocation + 1);
		QVERIFY(modalDriver.isDone());

		// the location of the computer cannot be removed, others can be added and removed
		computerManager.removeLocation(localComputerLocation());
		computerManager.addLocation(DelayedBrokerClient::location(0).name());
		QCOMPARE(rows(model).size(), 2);
		computerManager.removeLocation(DelayedBrokerClient::location(0).name());
		QCOMPARE(rows(model), QStringList{localComputerLocation()});
	}

	void automaticSelectionWithRemoteDirectory()
	{
		VeyonCore::config().setAutoSelectCurrentLocation(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		QSignalSpy selectionReset(&computerManager, &ComputerManager::computerSelectionReset);
		QVERIFY(computerManager.selectedComputers({}).isEmpty());

		QVERIFY(QTest::qWaitFor([&]() { return computerManager.selectedComputers({}).size() == DelayedBrokerClient::HostsPerLocation + 1; }, Timeout));
		QCOMPARE(names(computerManager.selectedComputers({})), computersAtLocalComputerLocation());
		QVERIFY(selectionReset.isEmpty() == false);
		QCOMPARE(rows(computerManager.computerTreeModel()).size(), DelayedBrokerClient::LocationCount);

		// once only
		const auto model = computerManager.computerTreeModel();
		QVERIFY(model->setData(model->index(DelayedBrokerClient::LocalComputerLocation, 0), Qt::Unchecked, Qt::CheckStateRole));
		directory.update();
		QTest::qWait(500);
		QVERIFY(computerManager.selectedComputers({}).isEmpty());
	}

	// computers selected while the location was not known yet stay selected
	void automaticSelectionKeepsSelection()
	{
		VeyonCore::config().setAutoSelectCurrentLocation(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->localComputerLocationDelay = 1000;
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return model->rowCount(model->index(0, 0)) == DelayedBrokerClient::HostsPerLocation; }, Timeout));
		QVERIFY(model->setData(model->index(0, 0, model->index(0, 0)), Qt::Checked, Qt::CheckStateRole));
		QCOMPARE(names(computerManager.selectedComputers({})), QStringList{QStringLiteral("pc0-0")});

		QVERIFY(QTest::qWaitFor([&]() {
			return model->rowCount(model->index(DelayedBrokerClient::LocalComputerLocation, 0)) == DelayedBrokerClient::HostsPerLocation + 1;
		}, Timeout));
		QTest::qWait(500);
		QCOMPARE(names(computerManager.selectedComputers({})), QStringList{QStringLiteral("pc0-0")});
	}

	// the message is shown once all locations have been fetched and the computer is in none of them
	void unknownComputerWithRemoteDirectory()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(false);
		client->localComputerLocationDelay = 500;
		RemoteObjectDirectory directory(client, nullptr);

		QString message;
		int populatedLocations = -1;
		ModalDriver modalDriver({[&](QWidget* widget) {
			populatedLocations = 0;
			const auto locations = directory.objects(directory.rootObject());
			for (const auto& location : locations)
			{
				populatedLocations += location.isPopulated() ? 1 : 0;
			}
			ModalDriver::answer(QMessageBox::Ok, &message)(widget);
		}});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);

		QVERIFY(QTest::qWaitFor([&]() { return modalDriver.isDone(); }, Timeout));
		QCOMPARE(populatedLocations, DelayedBrokerClient::LocationCount);
		QVERIFY(message.contains(QLatin1String("location of this computer")));
		QCOMPARE(computerManager.computerTreeModel()->rowCount(), 0);

		// not again
		directory.update();
		QTest::qWait(500);
		QVERIFY(modalDriver.isDone());
	}

	// no message for a directory which is not available; the location is found after a retry
	void unavailableRemoteDirectory()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);
		VeyonCore::config().setAutoSelectCurrentLocation(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->available = false;
		RemoteObjectDirectory directory(client, nullptr);

		ModalDriver modalDriver({});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, Timeout));
		QTest::qWait(600);
		QVERIFY(isBusyOrErrorLabelOnly(model));
		QVERIFY(model->data(model->index(0, 0), DirectoryObjectModel::NameRole).toString().contains(QLatin1String("broker down")));

		client->available = true;
		directory.retry();
		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{localComputerLocation()}; }, Timeout));
		QVERIFY(QTest::qWaitFor([&]() { return computerManager.selectedComputers({}).size() == DelayedBrokerClient::HostsPerLocation + 1; }, Timeout));
		QVERIFY(modalDriver.isDone());
	}

	// the computers of the own location arrive with a later attempt only
	void busyRemoteDirectory()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->localComputerLocationFailures = 2;
		RemoteObjectDirectory directory(client, nullptr);
		directory.setFetchRetryDelay(300);

		ModalDriver modalDriver({});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{localComputerLocation()}; }, Timeout));
		QCOMPARE(client->localComputerLocationFailures, 0);
		QVERIFY(modalDriver.isDone());
	}

	// directories in the same process have their objects when the computer manager is created
	void immediateDirectory()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);
		VeyonCore::config().setAutoSelectCurrentLocation(true);

		ImmediateDirectory directory(true);
		ModalDriver modalDriver({});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);

		QCOMPARE(rows(computerManager.computerTreeModel()), QStringList{localComputerLocation()});
		QCOMPARE(names(computerManager.selectedComputers({})), computersAtLocalComputerLocation());
		QTest::qWait(500);
		QVERIFY(modalDriver.isDone());
	}

	void unknownComputerWithImmediateDirectory()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		ImmediateDirectory directory(false);
		QString message;
		ModalDriver modalDriver({ModalDriver::answer(QMessageBox::Ok, &message)});
		// the message is shown before the constructor returns
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);

		QVERIFY(modalDriver.isDone());
		QVERIFY(message.contains(QLatin1String("location of this computer")));
		QCOMPARE(computerManager.computerTreeModel()->rowCount(), 0);
	}

	// the Delete key in the tree of the panel, which shows the computers sorted
	void removeLocationInPanel()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		ImmediateDirectory directory(true);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		computerManager.addLocation(DelayedBrokerClient::location(0).name());
		computerManager.addLocation(DelayedBrokerClient::location(2).name());
		const auto model = computerManager.computerTreeModel();
		QCOMPARE(rows(model).size(), 3);

		ComputerSelectPanel panel(computerManager);
		const auto treeView = panel.findChild<QTreeView*>();
		QVERIFY(treeView);
		// not the order of the directory
		treeView->sortByColumn(0, Qt::DescendingOrder);
		const auto viewModel = treeView->model();
		QCOMPARE(rows(viewModel), (QStringList{QStringLiteral("Room 2"), QStringLiteral("Room 1"), QStringLiteral("Room 0")}));

		// a computer is not a location
		treeView->expandAll();
		treeView->setCurrentIndex(viewModel->index(0, 0, viewModel->index(0, 0)));
		QTest::keyClick(treeView, Qt::Key_Delete);
		QCOMPARE(rows(model).size(), 3);

		// the location of the computer itself stays
		treeView->setCurrentIndex(viewModel->index(1, 0));
		QTest::keyClick(treeView, Qt::Key_Delete);
		QCOMPARE(rows(model).size(), 3);

		// the selected location is removed, not the one at its position in the directory
		treeView->setCurrentIndex(viewModel->index(0, 0));
		QTest::keyClick(treeView, Qt::Key_Delete);
		QCOMPARE(rows(model), (QStringList{QStringLiteral("Room 0"), QStringLiteral("Room 1")}));
	}

	// an outage of the directory service neither changes the computers nor their selection
	void outageOfRemoteDirectory()
	{
		VeyonCore::config().setAutoSelectCurrentLocation(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return computerManager.selectedComputers({}).size() == DelayedBrokerClient::HostsPerLocation + 1; }, Timeout));
		QVERIFY(QTest::qWaitFor([&]() { return model->rowCount(model->index(DelayedBrokerClient::LocationCount - 1, 0)) == DelayedBrokerClient::HostsPerLocation; }, Timeout));
		const auto selectedComputers = computerManager.selectedComputers({});
		const auto locations = rows(model);
		QCOMPARE(locations.size(), DelayedBrokerClient::LocationCount);

		QSignalSpy selectionReset(&computerManager, &ComputerManager::computerSelectionReset);
		QSignalSpy rowsRemoved(model, &QAbstractItemModel::rowsRemoved);
		const auto sameSelection = [&]() {
			const auto computers = computerManager.selectedComputers({});
			if (computers.size() != selectedComputers.size())
			{
				return false;
			}
			for (int index = 0; index < computers.size(); ++index)
			{
				if (computers.at(index) != selectedComputers.at(index))
				{
					return false;
				}
			}
			return true;
		};

		// failed update (timer, F5): the computers stay, the error is shown next to them
		client->available = false;
		// (the model testers of test builds request updates as well, one of them may still be answered)
		QVERIFY(QTest::qWaitFor([&]() {
			directory.update();
			return directory.status() == RemoteObjectDirectory::Status::Failed;
		}, Timeout));
		QVERIFY(sameSelection());
		QCOMPARE(rows(model).mid(0, locations.size()), locations);
		QCOMPARE(rows(model).size(), locations.size() + 1);
		QVERIFY(rows(model).constLast().contains(QLatin1String("broker down")));

		directory.retry();
		QVERIFY(sameSelection());
		QVERIFY(QTest::qWaitFor([&]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, Timeout));
		QVERIFY(sameSelection());
		QVERIFY(rowsRemoved.count() <= 2);

		// and are still the same when the directory answers again
		client->available = true;
		directory.retry();
		QVERIFY(QTest::qWaitFor([&]() { return directory.status() == RemoteObjectDirectory::Status::Ready; }, Timeout));
		QTest::qWait(300);
		QVERIFY(sameSelection());
		QCOMPARE(rows(model), locations);
		QVERIFY(selectionReset.isEmpty());
	}

	// the saved selection is not lost if the directory has not been available at all
	void savedSelectionWithUnavailableRemoteDirectory()
	{
		const QJsonArray checkedObjects{DelayedBrokerClient::host(2, 1).uid().toString()};
		m_userConfiguration->setCheckedDirectoryObjects(checkedObjects);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->available = false;
		RemoteObjectDirectory directory(client, nullptr);
		{
			ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
			QVERIFY(QTest::qWaitFor([&]() { return directory.status() == RemoteObjectDirectory::Status::Failed; }, Timeout));
			QVERIFY(computerManager.selectedComputers({}).isEmpty());
		}
		QCOMPARE(m_userConfiguration->checkedDirectoryObjects(), checkedObjects);

		// saved as usual once the directory has been available
		client->available = true;
		{
			ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
			directory.retry();
			QVERIFY(QTest::qWaitFor([&]() { return computerManager.selectedComputers({}).size() == 1; }, Timeout));
			const auto model = computerManager.computerTreeModel();
			QVERIFY(model->setData(model->index(0, 0, model->index(0, 0)), Qt::Checked, Qt::CheckStateRole));
		}
		QCOMPARE(m_userConfiguration->checkedDirectoryObjects().size(), 2);
	}

	// the selection of the last session is restored for objects which arrive later
	void savedSelectionWithRemoteDirectory()
	{
		m_userConfiguration->setCheckedDirectoryObjects({DelayedBrokerClient::host(2, 1).uid().toString()});

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);

		QVERIFY(QTest::qWaitFor([&]() { return computerManager.selectedComputers({}).size() == 1; }, Timeout));
		QCOMPARE(names(computerManager.selectedComputers({})), QStringList{QStringLiteral("pc2-1")});
	}
};


QTEST_MAIN(MasterComputerManagerTest)
#include "MasterComputerManagerTest.moc"
