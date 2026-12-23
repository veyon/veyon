// SPDX-FileCopyrightText: 2026 Tobias Junghans <tobydox@veyon.io>
// SPDX-License-Identifier: GPL-2.0-or-later

// Language of the documentation figures rendered by the figure generators and screenshot tests.
// Without VEYON_FIGURES_LANGUAGE the figures are English with US dates, independent of the locale
// of the build environment. VEYON_FIGURES_LANGUAGE=de renders them with the German translation of
// Veyon (veyon_de.qm from VEYON_FIGURES_TRANSLATIONS, by default the build's translations directory)
// and of Qt, and with German dates. The value is the language suffix of the .ts file (e.g. es_ES).

#pragma once

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QGuiApplication>
#include <QLayout>
#include <QLocale>
#include <QRect>
#include <QTranslator>
#include <QWidget>
#include <QtTest>

#include "VeyonCore.h"

#include <algorithm>

namespace FigureLanguage {

inline bool isTranslated()
{
	return qEnvironmentVariableIsEmpty("VEYON_FIGURES_LANGUAGE") == false;
}

// call before VeyonCore is created
inline void setDefaultLocale()
{
	const auto language = qEnvironmentVariable("VEYON_FIGURES_LANGUAGE");
	QLocale::setDefault(language.isEmpty() ? QLocale(QLocale::English, QLocale::UnitedStates) : QLocale(language));
}

// call after VeyonCore is created (it is initialized without translations)
inline bool loadTranslations()
{
	const auto language = qEnvironmentVariable("VEYON_FIGURES_LANGUAGE");
	if (language.isEmpty())
	{
		return true;
	}

	setDefaultLocale();

	const auto veyonDirectory = qEnvironmentVariable("VEYON_FIGURES_TRANSLATIONS",
													 QStringLiteral(VEYON_BINARY_DIR "/translations"));
	const auto qtDirectory = VeyonCore::qtTranslationsDirectory();

	auto qt = new QTranslator(QCoreApplication::instance());
	if (qt->load(QStringLiteral("qtbase_%1").arg(language), qtDirectory) ||
		qt->load(QStringLiteral("qtbase_%1").arg(language.section(QLatin1Char('_'), 0, 0)), qtDirectory))
	{
		QCoreApplication::installTranslator(qt);
	}
	else
	{
		qWarning() << "no Qt translation" << language << "in" << qtDirectory;
	}

	auto veyon = new QTranslator(QCoreApplication::instance());
	if (veyon->load(QStringLiteral("veyon_%1").arg(language), veyonDirectory) == false)
	{
		qCritical() << "no translation" << language << "in" << veyonDirectory;
		return false;
	}
	QCoreApplication::installTranslator(veyon);

	if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
	{
		QGuiApplication::setLayoutDirection(QLocale().textDirection());
	}
	return true;
}

// translated texts are often longer: let the widget grow to the height its layout needs
inline void fitHeight(QWidget* widget)
{
	if (isTranslated() == false)
	{
		return;
	}
	auto height = widget->minimumSizeHint().height();
	if (widget->layout() && widget->layout()->hasHeightForWidth())
	{
		height = std::max(height, widget->layout()->totalHeightForWidth(widget->width()));
	}
	if (height > widget->height())
	{
		widget->resize(widget->width(), height);
		QCoreApplication::processEvents();
	}
}

// the part of a rendered figure the documentation shows (e.g. "<name>-crop.png"): rectangle of a
// child widget in coordinates of the rendered widget, extended by a margin
inline QRect childRect(const QWidget* widget, const QWidget* child, int margin = 0)
{
	return QRect(child->mapTo(widget, QPoint(0, 0)), child->size()).adjusted(-margin, -margin, margin, margin) &
		widget->rect();
}

// rectangle of a crop within the rendered widget; empty if the crop lies outside of it
inline QRect cropRect(const QWidget* widget, const QRect& crop)
{
	return crop & widget->rect();
}

} // namespace FigureLanguage

// checks of English texts in tests that render figures: skipped for translated figures
#define VERIFY_ENGLISH(statement) \
	do \
	{ \
		if (FigureLanguage::isTranslated() == false) \
		{ \
			QVERIFY(statement); \
		} \
	} while (false)

#define COMPARE_ENGLISH(actual, expected) \
	do \
	{ \
		if (FigureLanguage::isTranslated() == false) \
		{ \
			QCOMPARE(actual, expected); \
		} \
	} while (false)

#define VERIFY2_ENGLISH(statement, description) \
	do \
	{ \
		if (FigureLanguage::isTranslated() == false) \
		{ \
			QVERIFY2(statement, description); \
		} \
	} while (false)
