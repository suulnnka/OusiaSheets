// OusiaSheets — the desktop application.
//
//   ousia [options] [file.ousia]
//
//   --screenshot <path.png>   write the window as it looks after opening the
//                             document and quit (used by the checks)
//   --size <width>x<height>   the window size, default 1440x900

#include "app/DocumentSession.h"
#include "ui/MainWindow.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QSize>
#include <QStringList>
#include <QStyleHints>
#include <QTimer>

#include <cstdio>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    // The interface is painted for a light palette and has no dark theme yet,
    // so a dark system colour scheme must not turn its text white.
    if (QApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark) {
        QApplication::styleHints()->setColorScheme(Qt::ColorScheme::Light);
    }
#endif
    QApplication::setApplicationName("OusiaSheets");
    QApplication::setOrganizationName("Ousia");
    QApplication::setApplicationVersion("0.1.0");
    QApplication::setFont(ousia::ui::theme().sans());

    QCommandLineParser parser;
    parser.setApplicationDescription("Apple Numbers 风格的自由画布电子表格");
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption screenshotOption("screenshot", "Write the window to this PNG file and quit.", "path");
    const QCommandLineOption sizeOption("size", "Window size, <width>x<height>.", "size", "1440x900");
    const QCommandLineOption delayOption("delay", "Milliseconds before the screenshot, for deferred work to settle.", "ms", "600");
    parser.addOption(screenshotOption);
    parser.addOption(sizeOption);
    parser.addOption(delayOption);
    parser.addPositionalArgument("file", "The document to open.");
    parser.process(app);

    QSize size(1440, 900);
    const QStringList parts = parser.value(sizeOption).split('x');
    if (parts.size() == 2 && parts[0].toInt() >= 400 && parts[1].toInt() >= 300) {
        size = QSize(parts[0].toInt(), parts[1].toInt());
    }

    ousia::app::DocumentSession session;
    ousia::ui::MainWindow window(session);
    window.resize(size);
    window.show();

    const QStringList positional = parser.positionalArguments();
    if (!positional.isEmpty()) {
        window.openFile(positional.first().toStdString());
    }

    if (parser.isSet(screenshotOption)) {
        // Everything is in place once the event loop has run: layout, the
        // first paint, the deferred recalculation slices.
        const int delay = qMax(0, parser.value(delayOption).toInt());
        QTimer::singleShot(delay, &window, [&window, &app, &parser, &screenshotOption] {
            const QString path = parser.value(screenshotOption);
            const bool saved = window.grab().save(path);
            if (!saved) {
                std::fputs("ousia: cannot write the screenshot\n", stderr);
            }
            app.exit(saved ? 0 : 1);
        });
    }

    return app.exec();
}
