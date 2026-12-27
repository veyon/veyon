// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "IpcMessage.h"
#include "PluginInterface.h"

#include <functional>

// clazy:excludeall=copyable-polymorphic

// optional interface for plugins which handle requests of session servers inside veyon-service
// (IPC command PluginRequest, docs/specs/02-ipc.md §6c), e.g. to change system-wide state which
// the session server isn't allowed to change itself; the plugin is addressed by its UID
class ServiceIpcHandlerInterface
{
public:
	using Response = IpcMessage::Response;
	// may be called from any thread; the request ID of the response is filled in by core
	using ResponseHandler = std::function<void(const Response& response)>;

	// the session server which sent the request
	struct Client
	{
		int sessionId = -1;
		QString platformSessionId{};
	};

	// called for every PluginRequest addressed to this plugin: in the thread of the plugin object, on
	// Windows in the IPC thread of the service instead (its main thread runs no event loop), so the
	// handler has to be thread-safe and must not block there;
	// command and arguments come from a session server and have to be validated strictly (unknown
	// command: IpcProtocol::Error::UnknownCommandError, invalid arguments: BadRequestError);
	// responseHandler has to be called exactly once, also later; never pass secrets in either direction
	virtual void handleServiceIpcRequest(const Client& client, const QString& command, const QJsonObject& arguments,
										 const ResponseHandler& responseHandler) = 0;
};

#define ServiceIpcHandlerInterface_iid "io.veyon.Veyon.Plugins.ServiceIpcHandlerInterface"

Q_DECLARE_INTERFACE(ServiceIpcHandlerInterface, ServiceIpcHandlerInterface_iid)
