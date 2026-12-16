// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QTest>

#include "CommandLineDispatcher.h"

// a module (`tls`) provided by two plugins (06-pki.md §1: pki and pki-authority)
class TestCommands : public QObject, public CommandLinePluginInterface
{
	Q_OBJECT
	Q_INTERFACES(CommandLinePluginInterface)
public:
	TestCommands(const QString& module, const QStringList& commands, int exitCodeOffset, bool hasMain = false) :
		m_module(module),
		m_commands(commands),
		m_exitCodeOffset(exitCodeOffset),
		m_hasMain(hasMain)
	{
	}

	int exitCode(RunResult result) const override
	{
		return result == Successful || result == NoResult ? 0 : m_exitCodeOffset + int(result);
	}

	QString commandLineModuleName() const override
	{
		return m_module;
	}
	QString commandLineModuleHelp() const override
	{
		return QStringLiteral("help of %1").arg(m_module);
	}
	QStringList commands() const override
	{
		return m_commands;
	}
	QString commandHelp(const QString& command) const override
	{
		return command;
	}

	QStringList calls;

public Q_SLOTS:
	CommandLinePluginInterface::RunResult handle_help(const QStringList& arguments)
	{
		calls.append(QStringLiteral("help:") + arguments.join(QLatin1Char(',')));
		return NoResult;
	}
	CommandLinePluginInterface::RunResult handle_pins(const QStringList& arguments)
	{
		calls.append(QStringLiteral("pins:") + arguments.join(QLatin1Char(',')));
		return Successful;
	}
	CommandLinePluginInterface::RunResult handle_ca(const QStringList& arguments)
	{
		calls.append(QStringLiteral("ca:") + arguments.join(QLatin1Char(',')));
		return arguments.isEmpty() ? NotEnoughArguments : Successful;
	}
	CommandLinePluginInterface::RunResult handle_reset_host(const QStringList& arguments)
	{
		calls.append(QStringLiteral("reset-host:") + arguments.join(QLatin1Char(',')));
		return Failed;
	}
	CommandLinePluginInterface::RunResult handle_main()
	{
		calls.append(QStringLiteral("main"));
		return m_hasMain ? NoResult : Unknown;
	}

private:
	const QString m_module;
	const QStringList m_commands;
	const int m_exitCodeOffset;
	const bool m_hasMain;
};


class CommandLineDispatcherTest : public QObject
{
	Q_OBJECT
private Q_SLOTS:
	void commandRunsInThePluginListingIt()
	{
		TestCommands pki(QStringLiteral("tls"), {QStringLiteral("help"), QStringLiteral("pins")}, 100);
		TestCommands authority(QStringLiteral("tls"), {QStringLiteral("help"), QStringLiteral("ca"), QStringLiteral("reset-host")}, 200);
		const CommandLineDispatcher dispatcher({&pki, &authority});

		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("pins"), QStringLiteral("list")}), 0);
		QCOMPARE(pki.calls, QStringList{QStringLiteral("pins:list")});

		// both plugins have a handle_ca() slot (TestCommands), only the second lists "ca"
		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("ca")}),
				 200 + int(CommandLinePluginInterface::NotEnoughArguments));
		QCOMPARE(authority.calls, QStringList{QStringLiteral("ca:")});

		// "reset-host" → handle_reset_host(); the exit code is the one of the handling plugin
		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("reset-host"), QStringLiteral("pc1")}),
				 200 + int(CommandLinePluginInterface::Failed));
		QCOMPARE(authority.calls.last(), QStringLiteral("reset-host:pc1"));
	}

	void helpGoesToThePluginOfTheCommand()
	{
		TestCommands pki(QStringLiteral("tls"), {QStringLiteral("help"), QStringLiteral("pins")}, 100);
		TestCommands authority(QStringLiteral("tls"), {QStringLiteral("help"), QStringLiteral("ca")}, 200);
		const CommandLineDispatcher dispatcher({&pki, &authority});

		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("help"), QStringLiteral("ca")}), 0);
		QCOMPARE(authority.calls, QStringList{QStringLiteral("help:ca")});
		QVERIFY(pki.calls.isEmpty());

		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("help"), QStringLiteral("pins")}), 0);
		QCOMPARE(pki.calls, QStringList{QStringLiteral("help:pins")});

		// no or an unknown command: the merged command list (no plugin is called)
		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("help")}), 0);
		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("tls"), QStringLiteral("help"), QStringLiteral("nope")}), 0);
		QCOMPARE(pki.calls.count() + authority.calls.count(), 2);
	}

	void singlePluginModuleIsUnchanged()
	{
		TestCommands config(QStringLiteral("config"), {QStringLiteral("help")}, 100);
		const CommandLineDispatcher dispatcher({&config});

		// the plugin's own help handles the command argument
		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("config"), QStringLiteral("help"), QStringLiteral("x")}), 0);
		QCOMPARE(config.calls, QStringList{QStringLiteral("help:x")});

		// a handler which commands() does not list still runs (as before)
		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("config"), QStringLiteral("pins")}), 0);

		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("config"), QStringLiteral("unknown")}),
				 100 + int(CommandLinePluginInterface::InvalidCommand));

		// handle_main() for the module alone
		TestCommands shell(QStringLiteral("shell"), {}, 300, true);
		const CommandLineDispatcher shellDispatcher({&shell});
		QCOMPARE(shellDispatcher.run({QStringLiteral("cli"), QStringLiteral("shell")}), 0);
		QCOMPARE(shell.calls, QStringList{QStringLiteral("main")});

		// "main" as a command is no command (handle_main() takes no arguments)
		QCOMPARE(shellDispatcher.run({QStringLiteral("cli"), QStringLiteral("shell"), QStringLiteral("main")}),
				 300 + int(CommandLinePluginInterface::InvalidCommand));
		QCOMPARE(shell.calls, QStringList{QStringLiteral("main")});
	}

	void unknownModule()
	{
		TestCommands pki(QStringLiteral("tls"), {QStringLiteral("pins")}, 100);
		TestCommands authority(QStringLiteral("tls"), {QStringLiteral("ca")}, 200);
		TestCommands config(QStringLiteral("config"), {}, 300);
		const CommandLineDispatcher dispatcher({&pki, &authority, &config});

		QCOMPARE(dispatcher.run({QStringLiteral("cli"), QStringLiteral("nope")}), std::nullopt);
		QCOMPARE(dispatcher.run({QStringLiteral("cli")}), std::nullopt);
		QCOMPARE(dispatcher.moduleHelpStrings(),
				 (QStringList{QStringLiteral("config - help of config"), QStringLiteral("tls - help of tls")}));
	}
};

QTEST_GUILESS_MAIN(CommandLineDispatcherTest)
#include "CommandLineDispatcherTest.moc"
