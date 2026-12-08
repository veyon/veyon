// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QApplication>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QtTest>

#include <functional>

// Answers the modal dialogs a widget opens (file dialogs, other dialogs, message boxes), one step per
// dialog in the given order. A failed step or an unexpected dialog is closed instead of blocking the
// test; isDone() is false then.
// (no Q_OBJECT: only a lambda connection, so that including tests need no moc for it)
class ModalDriver : public QObject
{
public:
	using Step = std::function<void(QWidget*)>;

	explicit ModalDriver(const QList<Step>& steps) :
		m_steps(steps)
	{
		connect(&m_timer, &QTimer::timeout, this, [this]() {
			const auto widget = QApplication::activeModalWidget();
			if (widget == nullptr)
			{
				return;
			}
			if (widget != m_current && m_steps.isEmpty() == false)
			{
				m_current = widget;
				m_stalledTicks = 0;
				m_steps.takeFirst()(widget);
			}
			// a failed step or an unexpected dialog: close it instead of blocking the test
			else if (++m_stalledTicks > MaximumStalledTicks)
			{
				m_failed = true;
				m_stalledTicks = 0;
				if (auto dialog = qobject_cast<QDialog*>(widget))
				{
					dialog->reject();
				}
				else
				{
					widget->close();
				}
			}
		});
		m_timer.start(10);
	}

	bool isDone() const
	{
		return m_steps.isEmpty() && m_failed == false;
	}

	static Step chooseFile(const QString& fileName)
	{
		return [fileName](QWidget* widget) {
			auto dialog = qobject_cast<QFileDialog*>(widget);
			QVERIFY(dialog);
			// selectFile() depends on the file system model being populated
			auto fileNameEdit = dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
			QVERIFY(fileNameEdit);
			fileNameEdit->setText(fileName);
			static_cast<QDialog*>(dialog)->accept();
		};
	}

	static Step acceptDialog()
	{
		return [](QWidget* widget) {
			auto buttonBox = widget->findChild<QDialogButtonBox*>();
			QVERIFY(buttonBox);
			QVERIFY(buttonBox->button(QDialogButtonBox::Ok)->isEnabled());
			buttonBox->button(QDialogButtonBox::Ok)->click();
		};
	}

	static Step answer(QMessageBox::StandardButton button, QString* text = nullptr)
	{
		return [button, text](QWidget* widget) {
			auto messageBox = qobject_cast<QMessageBox*>(widget);
			QVERIFY(messageBox);
			if (text)
			{
				*text = messageBox->text();
			}
			messageBox->button(button)->click();
		};
	}

private:
	static constexpr int MaximumStalledTicks = 300;

	QList<Step> m_steps;
	QTimer m_timer;
	QPointer<QWidget> m_current;
	int m_stalledTicks = 0;
	bool m_failed = false;
};
