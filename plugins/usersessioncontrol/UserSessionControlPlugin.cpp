// SPDX-FileCopyrightText: 2017-2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QMessageBox>

#include "MessageContext.h"
#include "UserLoginDialog.h"
#include "UserSessionControlPlugin.h"
#include "VeyonConfiguration.h"
#include "VeyonMasterInterface.h"
#include "VncClientTransport.h"
#include "platform/Platform.h"
#include "platform/SessionFunctions.h"
#include "platform/UserFunctions.h"


UserSessionControlPlugin::UserSessionControlPlugin(QObject* parent) :
	QObject(parent),
	m_userLoginFeature(QStringLiteral("UserLogin"),
					   Feature::Flag::Action | Feature::Flag::Master | Feature::Flag::Service,
					   Feature::Uid("7310707d-3918-460d-a949-65bd152cb958"),
					   Feature::Uid(),
					   tr("Log in"), {},
					   tr("Click this button to log in a specific user on all computers."),
					   QStringLiteral(":/usersessioncontrol/login-user.png")),
	m_userLogoffFeature(QStringLiteral("UserLogoff"),
						Feature::Flag::Action | Feature::Flag::Master | Feature::Flag::Service,
						Feature::Uid("7311d43d-ab53-439e-a03a-8cb25f7ed526"),
						Feature::Uid(),
						tr("Log off"), {},
						tr("Click this button to log off users from all computers."),
						QStringLiteral(":/usersessioncontrol/logout-user.png")),
	m_features({m_userLoginFeature, m_userLogoffFeature})
{
}



QStringList UserSessionControlPlugin::sensitiveArguments(Feature::Uid featureUid) const
{
	if (featureUid == m_userLoginFeature.uid())
	{
		return sensitiveArgumentKeys({Argument::Password});
	}

	return {};
}



QString UserSessionControlPlugin::unavailableReason(Feature::Uid featureUid,
													const ComputerControllerList& computerControllers) const
{
	if (featureUid != m_userLoginFeature.uid() || computerControllers.isEmpty())
	{
		return {};
	}

	// once for all computers: parses the CA certificates and pins, and logs invalid entries (review B6)
	const auto policy = TlsClientPolicy::fromConfiguration();

	QString firstReason;
	for (const auto& computerController : computerControllers)
	{
		// the same rule as in userLoginComputerControllers(), for connected computers only: the
		// transport of a closed connection says nothing about the next one
		const auto connected = computerController.isNull() == false &&
			computerController->state() == ComputerController::State::Connected;
		if (computerController.isNull() ||
			(connected && VncClientTransport::allowsCredentialArguments(computerController->transportState(), policy)))
		{
			return {};
		}

		if (firstReason.isEmpty())
		{
			const auto transportState = computerController->transportState();
			if (transportState == TransportState::Failed &&
				computerController->transportError() == TlsError::TlsRequiredPeerPlain)
			{
				// Veyon 4.11 or encryption disabled on it (review F10)
				firstReason = tr("Computer does not support encrypted connections");
			}
			else if (transportState == TransportState::TlsEphemeral)
			{
				// nothing to verify: the computer has no host key (review H8)
				firstReason = tr("Computer has no host key (temporary key)");
			}
			else
			{
				firstReason = connected == false || transportState == TransportState::Unknown ?
					tr("Computer not connected") :
					tr("Requires verified connection security");
			}
		}
	}

	return firstReason;
}



bool UserSessionControlPlugin::controlFeature(Feature::Uid featureUid, Operation operation, const QVariantMap& arguments,
											  const ComputerControllerList& computerControllers)
{
	if (operation != Operation::Start)
	{
		return false;
	}

	if (featureUid == m_userLoginFeature.uid())
	{
		const auto username = arguments.value(argToString(Argument::Username)).toString();
		const auto password = arguments.value(argToString(Argument::Password)).toByteArray();
		if (username.isEmpty())
		{
			return false;
		}

		ComputerControllerList refusedComputerControllers;
		const auto allowedComputerControllers = userLoginComputerControllers(computerControllers, &refusedComputerControllers);
		for (const auto& computerController : std::as_const(refusedComputerControllers))
		{
			vWarning() << "not sending user login to" << computerController->computerName()
					   << "- credentials not sent: server identity not verified ("
					   << computerController->transportState() << ")";
		}

		if (allowedComputerControllers.isEmpty() == false)
		{
			// the password is a plain argument: confidentiality comes from TLS, and the argument is
			// redacted in logs (sensitiveArguments())
			// marked as carrying credentials: the connection thread checks the rule again before
			// sending, against the transport the message actually goes out on
			sendFeatureMessage(FeatureMessage{featureUid, FeatureMessage::Command::Default}
								   .addArgument(Argument::Username, username)
								   .addArgument(Argument::Password, password)
								   .setCarriesCredentials(),
							   allowedComputerControllers);
		}

		return refusedComputerControllers.isEmpty();
	}

	if (featureUid == m_userLogoffFeature.uid())
	{
		sendFeatureMessage(FeatureMessage{featureUid, FeatureMessage::Command::Default}, computerControllers);

		return true;
	}

	return false;
}



bool UserSessionControlPlugin::startFeature(VeyonMasterInterface& master, const Feature& feature,
											const ComputerControllerList& computerControllers)
{
	Q_UNUSED(master)

	if (feature == m_userLoginFeature)
	{
		ComputerControllerList refusedComputerControllers;
		const auto allowedComputerControllers = userLoginComputerControllers(computerControllers, &refusedComputerControllers);
		if (refusedComputerControllers.isEmpty() == false)
		{
			QStringList computerNames;
			for (const auto& computerController : std::as_const(refusedComputerControllers))
			{
				computerNames.append(computerController->computerName());
			}

			const auto message = tr("For security reasons the login credentials are not sent to the following computers "
									"because their connection is not encrypted or their identity could not be verified:"
									"\n\n%1");
			if (allowedComputerControllers.isEmpty())
			{
				QMessageBox::critical(master.mainWindow(), feature.displayName(), message.arg(computerNames.join(QStringLiteral(", "))));
				return true;
			}
			QMessageBox::warning(master.mainWindow(), feature.displayName(), message.arg(computerNames.join(QStringLiteral(", "))));
		}

		UserLoginDialog loginDialog(master.mainWindow());
		if (loginDialog.exec())
		{
			return controlFeature(feature.uid(), Operation::Start,
								  {{argToString(Argument::Username), loginDialog.username()},
								   {argToString(Argument::Password), loginDialog.password().toUnprotectedByteArray()}},
								  allowedComputerControllers);
		}
	}
	else if (feature == m_userLogoffFeature)
	{
		const auto executeOnAllComputers =
			computerControllers.size() >= master.filteredComputerControllers().size();

		if (confirmFeatureExecution(feature, executeOnAllComputers, master.mainWindow()) == false)
		{
			return true;
		}

		return controlFeature(feature.uid(), Operation::Start, {}, computerControllers);
	}

	return false;
}



bool UserSessionControlPlugin::handleFeatureMessage(VeyonServerInterface& server,
													const MessageContext& messageContext,
													const FeatureMessage& message)
{
	Q_UNUSED(server)

	if (message.featureUid() == m_userLoginFeature.uid())
	{
		// the password is a plain argument and therefore only accepted through TLS (05-tls.md §7);
		// masters of Veyon 4.11 and older (no TLS) can no longer log in users
		if (messageContext.isSecureTransport() == false)
		{
			vWarning() << "rejecting user login received over a connection without TLS";
			return true;
		}

		VeyonCore::platform().userFunctions().prepareLogon(
			message.argument(Argument::Username).toString(),
			Veyon::Platform::UserFunctions::Password::fromByteArray(message.argument(Argument::Password).toByteArray()));
		return true;
	}
	else if (message.featureUid() == m_userLogoffFeature.uid())
	{
		if (VeyonCore::platform().sessionFunctions().currentSessionHasUser())
		{
			VeyonCore::platform().userFunctions().logoff();
		}
		else
		{
			vDebug() << "not logging off since not running in a user session";
		}
		return true;
	}

	return false;
}



ComputerControllerList UserSessionControlPlugin::userLoginComputerControllers(const ComputerControllerList& computerControllers,
																			  ComputerControllerList* refusedComputerControllers)
{
	// the same credential rule as for the logon authentication, but never without TLS (05-tls.md §6, §7)
	const auto policy = TlsClientPolicy::fromConfiguration();

	ComputerControllerList allowedComputerControllers;
	for (const auto& computerController : computerControllers)
	{
		if (VncClientTransport::allowsCredentialArguments(computerController->transportState(), policy))
		{
			allowedComputerControllers.append(computerController);
		}
		else if (refusedComputerControllers)
		{
			refusedComputerControllers->append(computerController);
		}
	}

	return allowedComputerControllers;
}



bool UserSessionControlPlugin::confirmFeatureExecution(const Feature& feature, bool all, QWidget* parent)
{
	if (VeyonCore::config().confirmUnsafeActions() == false)
	{
		return true;
	}

	if (feature == m_userLogoffFeature)
	{
		return QMessageBox::question(parent, tr("Confirm user logoff"),
									 all ? tr("Do you really want to log off <b>ALL</b> users?") : tr("Do you really want to log off the selected users?")) ==
			QMessageBox::Yes;
	}

	return true;
}
