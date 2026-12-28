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
#include "DirectoryTreeModel.h"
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

	// the computer listed in another location as well
	static DirectoryObject localComputerIn(int locationIndex)
	{
		return DirectoryObject(DirectoryObject::Type::Host, QStringLiteral("local%1").arg(locationIndex), QHostInfo::localHostName(), {},
							   QStringLiteral("cn=local,ou=room%1").arg(locationIndex), {}, location(locationIndex).uid());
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
		requestAsync(command, arguments, handler, Priority::Normal);
	}

	void raisePriority(const QString& command, const QVariantMap& arguments, Priority priority) override
	{
		if (command == Command::DirectoryFetchObjects && priority == Priority::High)
		{
			prioritizedFetches.append(arguments.value(Key::ObjectUid).toString());
		}
	}

	void requestAsync(const QString& command, const QVariantMap& arguments, const ReplyHandler& handler, Priority priority) override
	{
		requests.append(command);
		if (command == Command::DirectoryFetchObjects && priority == Priority::High)
		{
			prioritizedFetches.append(arguments.value(Key::ObjectUid).toString());
		}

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
		else if (command == Command::DirectoryQueryObjects)
		{
			QVariantList objects;
			if (m_withLocalComputer && answerQueries &&
				arguments.value(Key::Value).toString().compare(localComputer().hostAddress(), Qt::CaseInsensitive) == 0)
			{
				objects.append(DirectoryBrokerMessage::objectToVariant(localComputer()));
			}
			reply = {0, command, {{Key::Objects, objects}}};
		}
		else if (command == Command::DirectoryQueryParents)
		{
			reply = {0, command, {{Key::Objects, QVariantList{DirectoryBrokerMessage::objectToVariant(location(LocalComputerLocation))}}}};
		}
		else if (command == Command::DirectoryFetchObjects)
		{
			for (int locationIndex = 0; locationIndex < LocationCount; ++locationIndex)
			{
				if (arguments.value(Key::ObjectUid).toString() != location(locationIndex).uid().toString())
				{
					continue;
				}

				replyDelay = locationDelays.value(locationIndex, delay);

				if (locationIndex == LocalComputerLocation)
				{
					replyDelay = localComputerLocationDelay;
					if (localComputerLocationFailures > 0)
					{
						--localComputerLocationFailures;
						reply = DirectoryBrokerMessage::error(0, localComputerLocationError);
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
				if (locationIndex != LocalComputerLocation && localComputerInAllLocations)
				{
					objects.append(DirectoryBrokerMessage::objectToVariant(localComputerIn(locationIndex)));
				}
				if (locationIndex == 0 && additionalComputer)
				{
					objects.append(DirectoryBrokerMessage::objectToVariant(host(0, HostsPerLocation)));
				}
				if (locationIndex == 0 && firstComputerRemoved)
				{
					objects.removeFirst();
				}
				reply = {0, command, {{Key::Objects, objects}}};
			}
		}

		QTimer::singleShot(replyDelay, this, [handler, reply]() { handler(reply); });
	}

	bool available = true;
	// whether the directory can tell the location of a computer without its locations being loaded
	bool answerQueries = true;
	// changes of the first location in the directory
	bool additionalComputer = false;
	bool firstComputerRemoved = false;
	bool localComputerInAllLocations = false;
	QLatin1String localComputerLocationError = Error::Timeout;
	QHash<int, int> locationDelays;
	QStringList requests;
	// object UIDs
	QStringList prioritizedFetches;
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



// many locations with many computers
class LargeDirectory : public ObjectDirectory
{
public:
	static constexpr int LocationCount = 300;
	static constexpr int HostsPerLocation = 30;

	LargeDirectory() :
		ObjectDirectory(nullptr)
	{
	}

	void update() override
	{
		for (int locationIndex = 0; locationIndex < LocationCount; ++locationIndex)
		{
			const auto location = DelayedBrokerClient::location(locationIndex);
			addOrUpdateObject(location, rootObject());
			for (int hostIndex = 0; hostIndex < HostsPerLocation; ++hostIndex)
			{
				addOrUpdateObject(DelayedBrokerClient::host(locationIndex, hostIndex), location);
			}
			setObjectPopulated(location);
		}
	}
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

	// reading the model must not depend on the number of all objects for every single object
	void directoryModelWalk()
	{
		LargeDirectory directory;
		QElapsedTimer timer;
		timer.start();
		directory.update();
		const auto updateTime = timer.elapsed();

		DirectoryTreeModel model(&directory);
		timer.start();
		int hosts = 0;
		for (int locationRow = 0; locationRow < model.rowCount(); ++locationRow)
		{
			const auto locationIndex = model.index(locationRow, 0);
			for (int hostRow = 0; hostRow < model.rowCount(locationIndex); ++hostRow)
			{
				const auto hostIndex = model.index(hostRow, 0, locationIndex);
				hosts += model.data(hostIndex, DirectoryObjectModel::TypeRole).value<DirectoryObject::Type>() == DirectoryObject::Type::Host &&
						model.data(hostIndex, DirectoryObjectModel::HostAddressRole).toString().isEmpty() == false &&
						hostIndex.parent() == locationIndex ?
					1 :
					0;
			}
		}
		const auto walkTime = timer.elapsed();
		QCOMPARE(hosts, LargeDirectory::LocationCount * LargeDirectory::HostsPerLocation);
		qWarning() << "filled in" << updateTime << "ms, walk over" << hosts << "computers in" << walkTime << "ms";
		// far below the time needed with a search through all objects per object (also in slow test builds)
		QVERIFY(walkTime < 3000);
	}

	// the directory object model is not searched as long as the directory has not answered, and not
	// again and again while the directory is not available
	void directorySearches()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(false);
		client->delay = 500;
		RemoteObjectDirectory directory(client, nullptr);

		QString message;
		ModalDriver modalDriver({ModalDriver::answer(QMessageBox::Ok, &message)});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		QTest::qWait(300);
		QCOMPARE(directory.status(), RemoteObjectDirectory::Status::Connecting);
		QCOMPARE(computerManager.directorySearches(), 0);

		// once all locations have been loaded
		QVERIFY(QTest::qWaitFor([&]() { return modalDriver.isDone(); }, Timeout));
		QVERIFY(directory.isCompletelyLoaded());
		const auto searches = computerManager.directorySearches();
		QVERIFY(searches >= 1);
		QVERIFY(searches <= 2);

		// an outage with its label, retries and the recovery
		client->delay = 20;
		client->available = false;
		QVERIFY(QTest::qWaitFor([&]() {
			directory.update();
			return directory.status() == RemoteObjectDirectory::Status::Failed;
		}, Timeout));
		for (int index = 0; index < 5; ++index)
		{
			directory.retry();
			QTest::qWait(100);
		}
		QCOMPARE(computerManager.directorySearches(), searches);

		client->available = true;
		directory.retry();
		QVERIFY(QTest::qWaitFor([&]() { return directory.isCompletelyLoaded(); }, Timeout));
		QTest::qWait(200);
		QCOMPARE(computerManager.directorySearches(), searches);

		// objects added later are looked at on their own
		client->additionalComputer = true;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return directory.childCount(directory.objects(directory.rootObject()).first().modelId()) == DelayedBrokerClient::HostsPerLocation + 1; }, Timeout));
		QCOMPARE(computerManager.directorySearches(), searches);
	}

	// the computers of the own location and of locations the user asks for are requested first
	void prioritizedLocations()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->localComputerLocationDelay = 500;
		client->locationDelays[2] = 500;
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		// the directory tells the location of this computer before its computers have arrived
		const auto localComputerLocationUid = DelayedBrokerClient::location(DelayedBrokerClient::LocalComputerLocation).uid().toString();
		QVERIFY(QTest::qWaitFor([&]() { return client->prioritizedFetches.contains(localComputerLocationUid); }, Timeout));
		QVERIFY(rows(model).contains(localComputerLocation()) == false);
		QVERIFY(client->requests.contains(QString(Command::DirectoryQueryObjects)));
		QVERIFY(client->requests.contains(QString(Command::DirectoryQueryParents)));
		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{localComputerLocation()}; }, Timeout));

		// a location is expanded or selected in a view
		const auto otherLocationUid = DelayedBrokerClient::location(0).uid().toString();
		QVERIFY(client->prioritizedFetches.contains(otherLocationUid) == false);
		computerManager.addLocation(DelayedBrokerClient::location(0).name());
		client->prioritizedFetches.clear();
		QVERIFY(QTest::qWaitFor([&]() { return rows(model).size() == 2; }, Timeout));
		QVERIFY(client->prioritizedFetches.isEmpty());
	}

	void prioritizedLocationOfView()
	{
		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->answerQueries = false;
		client->locationDelays[2] = 1000;
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return rows(model).size() == DelayedBrokerClient::LocationCount; }, Timeout));
		QTest::qWait(100);
		// neither of the two settings needing the location is enabled
		QVERIFY(client->requests.contains(QString(Command::DirectoryQueryObjects)) == false);

		// like a view expanding the location or the check box of the location being checked
		const auto locationIndex = model->index(2, 0);
		QVERIFY(model->canFetchMore(locationIndex));
		// (the model testers of test builds ask for all objects as well)
		client->prioritizedFetches.clear();
		model->fetchMore(locationIndex);
		QCOMPARE(client->prioritizedFetches, QStringList{DelayedBrokerClient::location(2).uid().toString()});
	}

	// computers added to or removed from a location are noticed with the next update, the others stay
	void changedLocation()
	{
		VeyonCore::config().setAutoSelectCurrentLocation(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return directory.isCompletelyLoaded() && computerManager.selectedComputers({}).size() == DelayedBrokerClient::HostsPerLocation + 1; }, Timeout));
		const auto selectedComputers = names(computerManager.selectedComputers({}));
		QCOMPARE(rows(model, model->index(0, 0)), (QStringList{QStringLiteral("pc0-0"), QStringLiteral("pc0-1")}));

		QSignalSpy rowsRemoved(model, &QAbstractItemModel::rowsRemoved);
		QSignalSpy selectionReset(&computerManager, &ComputerManager::computerSelectionReset);

		client->additionalComputer = true;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return model->rowCount(model->index(0, 0)) == DelayedBrokerClient::HostsPerLocation + 1; }, Timeout));
		QCOMPARE(rows(model, model->index(0, 0)), (QStringList{QStringLiteral("pc0-0"), QStringLiteral("pc0-1"), QStringLiteral("pc0-2")}));
		QVERIFY(QTest::qWaitFor([&]() { return directory.hasPendingFetches() == false; }, Timeout));
		QVERIFY(rowsRemoved.isEmpty());

		client->firstComputerRemoved = true;
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return model->rowCount(model->index(0, 0)) == DelayedBrokerClient::HostsPerLocation; }, Timeout));
		QCOMPARE(rows(model, model->index(0, 0)), (QStringList{QStringLiteral("pc0-1"), QStringLiteral("pc0-2")}));
		QVERIFY(QTest::qWaitFor([&]() { return directory.hasPendingFetches() == false; }, Timeout));
		QCOMPARE(rowsRemoved.count(), 1);

		QCOMPARE(names(computerManager.selectedComputers({})), selectedComputers);
		QVERIFY(selectionReset.isEmpty());
	}

	// checked computers of locations which have not been loaded when the master is closed stay saved
	void savedSelectionWithPartlyLoadedRemoteDirectory()
	{
		const QJsonArray checkedObjects{DelayedBrokerClient::host(0, 1).uid().toString(), DelayedBrokerClient::host(2, 1).uid().toString(),
										QUuid::createUuid().toString()};
		m_userConfiguration->setCheckedDirectoryObjects(checkedObjects);

		const auto savedObjects = [this]() {
			QStringList uids;
			const auto objects = m_userConfiguration->checkedDirectoryObjects();
			for (const auto& object : objects)
			{
				uids.append(object.toString());
			}
			uids.sort();
			return uids;
		};
		const auto expectedObjects = savedObjects();

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->locationDelays[2] = 60000;
		RemoteObjectDirectory directory(client, nullptr);
		{
			ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
			QVERIFY(QTest::qWaitFor([&]() { return computerManager.selectedComputers({}).size() == 1; }, Timeout));
			QVERIFY(directory.isCompletelyLoaded() == false);
		}
		QCOMPARE(savedObjects(), expectedObjects);

		// a computer deselected meanwhile is not saved
		{
			ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
			const auto model = computerManager.computerTreeModel();
			QCOMPARE(computerManager.selectedComputers({}).size(), 1);
			QVERIFY(model->setData(model->index(1, 0, model->index(0, 0)), Qt::Unchecked, Qt::CheckStateRole));
		}
		QCOMPARE(savedObjects().size(), 2);
		QVERIFY(savedObjects().contains(DelayedBrokerClient::host(2, 1).uid().toString()));

		// with all locations loaded only the computers of the directory are saved
		m_userConfiguration->setCheckedDirectoryObjects(checkedObjects);
		const auto completeClient = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory completeDirectory(completeClient, nullptr);
		{
			ComputerManager computerManager(*m_userConfiguration, nullptr, &completeDirectory);
			QVERIFY(QTest::qWaitFor([&]() { return completeDirectory.isCompletelyLoaded() && computerManager.selectedComputers({}).size() == 2; }, Timeout));
		}
		QCOMPARE(savedObjects().size(), 2);
	}

	// no message as long as the computers of a location could not be received at all: the computer may
	// be one of them
	void locationWithoutAnswer()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->answerQueries = false;
		client->localComputerLocationFailures = 1;
		client->localComputerLocationError = Error::Denied;
		RemoteObjectDirectory directory(client, nullptr);

		ModalDriver modalDriver({});
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return directory.hasFailedFetches() && directory.hasPendingFetches() == false; }, Timeout));
		QVERIFY(directory.objects(directory.rootObject()).at(DelayedBrokerClient::LocalComputerLocation).isPopulated());
		QTest::qWait(500);
		QVERIFY(modalDriver.isDone());
		QCOMPARE(model->rowCount(), 0);
		const auto searches = computerManager.directorySearches();
		QVERIFY(searches <= 2);

		// the next update gets them
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{localComputerLocation()}; }, Timeout));
		QVERIFY(modalDriver.isDone());
		QVERIFY(directory.hasFailedFetches() == false);
	}

	// the first location in the order of the directory, whatever the order of the answers
	void computerInSeveralLocations()
	{
		VeyonCore::config().setShowCurrentLocationOnly(true);

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		client->answerQueries = false;
		client->localComputerInAllLocations = true;
		client->locationDelays[0] = 1000;
		client->localComputerLocationDelay = 500;
		RemoteObjectDirectory directory(client, nullptr);
		ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
		const auto model = computerManager.computerTreeModel();

		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{DelayedBrokerClient::location(2).name()}; }, Timeout));
		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{localComputerLocation()}; }, Timeout));
		QVERIFY(QTest::qWaitFor([&]() { return rows(model) == QStringList{DelayedBrokerClient::location(0).name()}; }, Timeout));
		QVERIFY(QTest::qWaitFor([&]() { return directory.isCompletelyLoaded(); }, Timeout));
		QTest::qWait(200);
		QCOMPARE(rows(model), QStringList{DelayedBrokerClient::location(0).name()});

		// the same with all objects there at once
		ComputerManager otherComputerManager(*m_userConfiguration, nullptr, &directory);
		QCOMPARE(rows(otherComputerManager.computerTreeModel()), QStringList{DelayedBrokerClient::location(0).name()});
	}

	// refreshing the locations takes longer than the time between two updates
	void slowRefresh()
	{
		const auto staleObject = QUuid::createUuid().toString();
		m_userConfiguration->setCheckedDirectoryObjects({DelayedBrokerClient::host(0, 1).uid().toString(), staleObject});

		const auto client = std::make_shared<DelayedBrokerClient>(true);
		RemoteObjectDirectory directory(client, nullptr);
		const auto fetches = [&client]() { return client->requests.count(QString(Command::DirectoryFetchObjects)); };
		{
			ComputerManager computerManager(*m_userConfiguration, nullptr, &directory);
			QVERIFY(QTest::qWaitFor([&]() { return directory.isCompletelyLoaded() && computerManager.selectedComputers({}).size() == 1; }, Timeout));
			// (in test builds an update may have been requested by a model tester)
			QTest::qWait(300);
			QVERIFY(QTest::qWaitFor([&]() { return directory.isCompletelyLoaded(); }, Timeout));

			client->locationDelays[0] = 1000;
			client->locationDelays[2] = 1000;
			client->localComputerLocationDelay = 1000;
			client->requests.clear();

			for (int index = 0; index < 4; ++index)
			{
				directory.update();
				QTest::qWait(150);
				// one request per location, not one per location and update
				QCOMPARE(fetches(), DelayedBrokerClient::LocationCount);
				// and the refresh neither delays the detection of the location nor the saving of the selection
				QVERIFY(directory.hasPendingFetches() == false);
				QVERIFY(directory.isCompletelyLoaded());
			}
		}
		// saved while the refresh is running: objects which are no longer in the directory are dropped
		QCOMPARE(m_userConfiguration->checkedDirectoryObjects(), QJsonArray{DelayedBrokerClient::host(0, 1).uid().toString()});

		// the next update after the refresh has finished starts another one
		QTest::qWait(1200);
		QCOMPARE(fetches(), DelayedBrokerClient::LocationCount);
		directory.update();
		QVERIFY(QTest::qWaitFor([&]() { return fetches() == 2 * DelayedBrokerClient::LocationCount; }, Timeout));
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
