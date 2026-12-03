// SPDX-FileCopyrightText: 2026 Veyon Community
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QByteArray>
#include <QElapsedTimer>
#include <QThread>

#include "BuiltinMacVncServer.h"
#include "MacVncConfigurationWidget.h"
#include "VeyonConfiguration.h"
#include "macvnc.h"

namespace {
// time the capture gets to deliver its first frame before it is reported as not working
constexpr auto CaptureStartTimeout = 5000;
}

BuiltinMacVncServer::BuiltinMacVncServer(QObject* parent) :
	QObject(parent),
	m_configuration(&VeyonCore::config())
{
}



QWidget* BuiltinMacVncServer::configurationWidget()
{
	return new MacVncConfigurationWidget(m_configuration);
}



void BuiltinMacVncServer::prepareServer()
{
}



bool BuiltinMacVncServer::runServer(int serverPort, const Password& password)
{
	macvnc_options_t options;
	macvnc_default_options(&options);
	options.port = serverPort;

	const auto passwordBytes = password.toByteArray();
	options.password = passwordBytes.isEmpty() ? nullptr : passwordBytes.constData();

	options.view_only = m_configuration.viewOnly();
	options.prevent_dimming = m_configuration.preventDimming();
	options.prevent_sleep = m_configuration.preventSleep();
	// -1 (the default): all displays in one framebuffer, which is what the screen selection of the master expects
	options.display = m_configuration.displayIndex();
	options.native_resolution = m_configuration.nativeResolution();
	// veyon-server connects through 127.0.0.1, the internal VNC server must not be reachable from the network
	options.listen_localhost = true;

	char errorBuffer[512] = {0};
	if (macvnc_start(&options, errorBuffer, sizeof(errorBuffer)) == false)
	{
		if (errorBuffer[0] != '\0')
		{
			vCritical() << "macvnc_start() failed:" << errorBuffer;
		}
		else
		{
			vCritical() << "macvnc_start() failed";
		}

		return false;
	}

	// the server keeps running if the screen can not be captured (e.g. as long as screen recording has not been
	// allowed for veyon-server) and starts capturing as soon as possible - just report the changes
	bool capturing = true;
	QElapsedTimer captureStartTimer;
	captureStartTimer.start();

	bool interrupted = false;
	while (macvnc_is_running())
	{
		if (macvnc_is_capturing() != capturing && (capturing == false || captureStartTimer.elapsed() > CaptureStartTimeout))
		{
			capturing = !capturing;
			if (capturing)
			{
				vInfo() << "screen capture is running";
			}
			else
			{
				char captureError[512] = {0};
				macvnc_get_last_error(captureError, sizeof(captureError));
				vCritical() << "the screen can not be captured:"
							<< (captureError[0] != '\0' ? captureError : "no frames received");
			}
		}

		if (QThread::currentThread()->isInterruptionRequested())
		{
			interrupted = true;
			vDebug() << "macVNC interruption requested";
			macvnc_stop();
			break;
		}

		QThread::msleep(250);
	}

	// also if the server has ended by itself: its thread, screen and descriptors are only released by macvnc_stop(),
	// which does nothing if it has been called already
	macvnc_stop();

	if (interrupted == false)
	{
		vCritical() << "MacVNC server terminated unexpectedly";
		return false;
	}

	return true;
}


IMPLEMENT_CONFIG_PROXY(MacVncConfiguration)
