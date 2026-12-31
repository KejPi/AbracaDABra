/*
 * This file is part of the AbracaDABra project
 *
 * MIT License
 *
 * Copyright (c) 2019-2026 Petr Kopecký <xkejpi (at) gmail (dot) com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining guiApp copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include <QByteArrayView>
#include <QCommandLineParser>
#include <QFontDatabase>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QTranslator>

#include "application.h"
#include "cli/clioptions.h"
#include "cli/clirunner.h"
#include "config.h"

#if HAVE_QTWIDGETS
#include <QApplication>
#else
#include <QGuiApplication>
#endif

#ifdef Q_OS_WIN
#include <windows.h>

#include <cstdio>
#include <iostream>
#endif

namespace
{
// Cheap pre-scan of the raw arguments for "--cli", done before QApplication/QGuiApplication is
// constructed: if headless CLI mode is requested we need "offscreen" as the QPA platform (used
// headlessly by SlideShowApp's QPixmap-based MOT slide decoding) set *before* the app object is
// created. A full QCommandLineParser can't run yet at this point since it needs a QCoreApplication.
bool argvRequestsCliMode(int argc, char *argv[])
{
    for (int i = 1; i < argc; ++i)
    {
        if (QString::fromLocal8Bit(argv[i]) == QLatin1String("--cli"))
        {
            return true;
        }
    }
    return false;
}

#ifdef Q_OS_WIN
void attachGuiConsole()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && GetLastError() != ERROR_ACCESS_DENIED)
    {
        return;
    }

    // The CRT initialized these streams before console attachment. Leave redirected streams alone.
    DWORD mode;
    FILE *stream = nullptr;
    if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode))
    {
        if (freopen_s(&stream, "CONOUT$", "w", stdout) != 0)
        {
            OutputDebugStringW(L"Failed to connect stdout to the console.\n");
        }
        std::cout.clear();
    }
    if (GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode))
    {
        if (freopen_s(&stream, "CONOUT$", "w", stderr) != 0)
        {
            OutputDebugStringW(L"Failed to connect stderr to the console.\n");
        }
        std::cerr.clear();
    }
}
#endif
}  // namespace

int main(int argc, char *argv[])
{
    QCoreApplication::setApplicationName("AbracaDABra");
    QCoreApplication::setApplicationVersion(PROJECT_VER);

    const bool cliMode = argvRequestsCliMode(argc, argv);
#ifdef Q_OS_WIN
    if (!cliMode)
    {
        attachGuiConsole();
    }
#endif
    if (cliMode && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
    {
        qputenv("QT_QPA_PLATFORM", "offscreen");
#ifdef Q_OS_WIN
        if (AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole())
        {
            // Fix CRT streams (needed for printf / std::cout / std::cin)
            FILE *fp = nullptr;
            freopen_s(&fp, "CONIN$", "r", stdin);
            freopen_s(&fp, "CONOUT$", "w", stdout);
            freopen_s(&fp, "CONOUT$", "w", stderr);

            // Fix the raw Win32 standard handles too — needed for anything
            // (like ftxui) that calls GetStdHandle() directly instead of
            // going through the CRT FILE* layer.
            HANDLE hIn = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            HANDLE hOut =
                CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            SetStdHandle(STD_INPUT_HANDLE, hIn);
            SetStdHandle(STD_OUTPUT_HANDLE, hOut);
            SetStdHandle(STD_ERROR_HANDLE, hOut);

            std::ios::sync_with_stdio(true);
            std::cin.clear();
            std::cout.clear();
            std::cerr.clear();
        }
#endif
    }

#if HAVE_QTWIDGETS
    QApplication guiApp(argc, argv);
#else
    QGuiApplication guiApp(argc, argv);
#endif

    if (cliMode)
    {
        CliConfig cliConfig;
        int exitCode = parseCliArguments(guiApp, &cliConfig);
        if (exitCode >= 0)
        {
            return exitCode;
        }
        return runCliApplication(guiApp, cliConfig);
    }
#if 0
    // Load and set custom fonts
    // int fontId = QFontDatabase::addApplicationFont(":/resources/fonts/OpenSans-VariableFont.ttf");
    // int fontId = QFontDatabase::addApplicationFont(":/resources/fonts/PublicSans-VariableFont_wght.ttf");
    int fontId = QFontDatabase::addApplicationFont(":/resources/fonts/DMSans-VariableFont_opsz,wght.ttf");
    if (fontId != -1)
    {
        QFont systemFont = guiApp.font();
        QStringList fontFamilies = QFontDatabase::applicationFontFamilies(fontId);
        if (!fontFamilies.isEmpty())
        {
            QFont font(fontFamilies.at(0));
            font.setWeight(QFont::Medium);              // Set default weight
            font.setPointSize(systemFont.pointSize());  // Set default size
            guiApp.setFont(font);
        }
    }
    // Load italic variant
    // QFontDatabase::addApplicationFont(":/resources/fonts/OpenSans-Italic-VariableFont.ttf");
    // QFontDatabase::addApplicationFont(":/resources/fonts/PublicSans-VariableFont_wght.ttf");
    QFontDatabase::addApplicationFont(":/resources/fonts/DMSans-Italic-VariableFont_opsz,wght.ttf");
#endif
    // QFont systemFont = guiApp.font();
    // systemFont.setPointSize(static_cast<int>(systemFont.pointSize() * 1.3185763888888888));
    // guiApp.setFont(systemFont);

    int currentExitCode = 0;
    do
    {
        // this is required for correct deployment of SDRplay
        if (qEnvironmentVariableIsEmpty("SOAPY_SDR_PLUGIN_PATH"))
        {
#ifdef Q_OS_MACOS
            qputenv("SOAPY_SDR_PLUGIN_PATH", QByteArrayView(QString(QCoreApplication::applicationDirPath() + "/../Plugins/SoapySDR").toUtf8()));
#endif
#ifdef Q_OS_WIN
            qputenv("SOAPY_SDR_PLUGIN_PATH", QByteArrayView(QString(QCoreApplication::applicationDirPath()).toUtf8()));
#endif
#ifdef Q_OS_LINUX
            qputenv("SOAPY_SDR_PLUGIN_PATH", QByteArrayView(QString(QCoreApplication::applicationDirPath() + "/../lib/SoapySDR/").toUtf8()));
#endif
        }
        QCommandLineParser parser;
        parser.setApplicationDescription(QObject::tr("Abraca DAB radio: DAB/DAB+ Software Defined Radio (SDR)"));
        parser.addHelpOption();
        parser.addVersionOption();

        QCommandLineOption cliOption("cli",
                                     QObject::tr("Run in headless CLI mode (web UI / terminal dashboard / commandline-only) instead of the GUI. "
                                                 "Run with --cli --help to see CLI-specific options."));
        parser.addOption(cliOption);

        // An option with a value
        QCommandLineOption iniFileOption(QStringList() << "i" << "ini",
                                         QObject::tr("Optional INI file. If not specified AbracaDABra.ini in system directory will be used."), "ini");
        parser.addOption(iniFileOption);

        QCommandLineOption slFileOption(
            QStringList() << "s" << "service-list",
            QObject::tr("Optional service list JSON file. If not specified ServiceList.json in system directory will be used."), "json");

        parser.addOption(slFileOption);

        // Process the actual command line arguments given by the user
        parser.process(guiApp);

        QString iniFile = parser.value(iniFileOption);
        QString slFile = parser.value(slFileOption);

#ifdef Q_OS_LINUX
        // Set icon
        guiApp.setWindowIcon(QIcon(":/resources/appIcon-linux.png"));
#endif

        // loading of translation
        // use system default or user selected
        QSettings *settings;
        if (iniFile.isEmpty())
        {
            settings =
                new QSettings(QSettings::IniFormat, QSettings::UserScope, QCoreApplication::applicationName(), QCoreApplication::applicationName());
        }
        else
        {
            settings = new QSettings(iniFile, QSettings::IniFormat);
        }

        QLocale::Language lang = QLocale::codeToLanguage(settings->value("language", QString("")).toString());

        delete settings;

        QTranslator translator;
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && QT_VERSION < QT_VERSION_CHECK(6, 7, 2)
        if (QLocale::AnyLanguage == lang)
        {  // system default
            if (translator.load(QLocale(), QLatin1String("AbracaDABra"), QLatin1String("_"), QLatin1String(":/i18n/gui")))
            {
                guiApp.installTranslator(&translator);
            }
        }
        else if (QLocale::English != lang)
        {  // user selected translation
            if (translator.load(QString("AbracaDABra_%1").arg(QLocale::languageToCode(lang)), QLatin1String(":/i18n/gui")))
            {
                guiApp.installTranslator(&translator);
            }
        }
#else
        if (QLocale::AnyLanguage == lang)
        {  // system default
#ifdef Q_OS_MACOS
            if (translator.load(QString("AbracaDABra_%1").arg(QLocale::languageToCode(QLocale().language())), QLatin1String(":/i18n")))
#else
            if (translator.load(QLocale(), QLatin1String("AbracaDABra"), QLatin1String("_"), QLatin1String(":/i18n")))
#endif
            {
                guiApp.installTranslator(&translator);
            }
        }
        else if (QLocale::English != lang)
        {  // user selected translation
            if (translator.load(QString("AbracaDABra_%1").arg(QLocale::languageToCode(lang)), QLatin1String(":/i18n")))
            {
                guiApp.installTranslator(&translator);
            }
        }
#endif

        Application app(iniFile, slFile);
        QObject::connect(
            app.qmlEngine(), &QQmlApplicationEngine::objectCreationFailed, &guiApp, []() { QCoreApplication::exit(-1); }, Qt::QueuedConnection);

        currentExitCode = guiApp.exec();
    } while (currentExitCode == Application::EXIT_CODE_RESTART);

    return currentExitCode;
}
