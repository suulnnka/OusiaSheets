#include "ui/Theme.h"

#include <QFontDatabase>
#include <QFontInfo>
#include <QVector>

#include <QStringList>

namespace ousia::ui {

namespace {

// The first installed family of *candidates*, in order of preference.
QString firstInstalled(const QStringList& candidates)
{
    const QStringList installed = QFontDatabase::families();
    for (const QString& candidate : candidates) {
        if (installed.contains(candidate, Qt::CaseInsensitive)) {
            return candidate;
        }
    }
    return {};
}

QString sansFamilyName()
{
    static const QString family = [] {
        // Inter is the family of the design; the others cover Chinese when it is absent.
        QString found = firstInstalled({"Inter", "Noto Sans CJK SC", "Source Han Sans SC", "WenQuanYi Micro Hei",
            "PingFang SC", "Microsoft YaHei", "Hiragino Sans GB", "Noto Sans"});
        return found.isEmpty() ? QFont{}.defaultFamily() : found;
    }();
    return family;
}

QString monospaceFamilyName()
{
    static const QString family = [] {
        QString found = firstInstalled({"JetBrains Mono", "Fira Code", "Cascadia Mono", "DejaVu Sans Mono",
            "Noto Sans Mono", "Liberation Mono", "Menlo", "Consolas"});
        return found.isEmpty() ? QFontDatabase::systemFont(QFontDatabase::FixedFont).family() : found;
    }();
    return family;
}

} // namespace

QString Theme::sansFamily() const
{
    return sansFamilyName();
}

QString Theme::monospaceFamily() const
{
    return monospaceFamilyName();
}

QFont Theme::sans(double size, QFont::Weight weight) const
{
    QFont font(sansFamilyName());
    // The family may lack bold or italic faces: let Qt synthesise them.
    font.setStyleStrategy(QFont::PreferAntialias);
    font.setPointSizeF(size > 0.0 ? size : baseFontSize);
    font.setWeight(weight);
    return font;
}

QFont Theme::monospace(double size) const
{
    QFont font(monospaceFamilyName());
    font.setStyleHint(QFont::Monospace);
    font.setPointSizeF(size > 0.0 ? size : baseFontSize);
    return font;
}

QColor Theme::color(std::string_view text, const QColor& fallback)
{
    // "#RRGGBB" or "#AARRGGBB".
    if ((text.size() == 7 || text.size() == 9) && text.front() == '#') {
        const QColor parsed(QString::fromUtf8(text.data(), static_cast<std::string::size_type>(text.size())));
        if (parsed.isValid()) {
            return parsed;
        }
    }
    return fallback;
}

const QVector<QColor>& Theme::chartPalette()
{
    static const QVector<QColor> palette{
        QColor("#6FA8F0"), QColor("#7ED3B2"), QColor("#5B8DBE"), QColor("#F2B65C"),
        QColor("#B79CF0"), QColor("#F09CB0"), QColor("#7FC8D8"), QColor("#D9A679"),
    };
    return palette;
}

const Theme& theme()
{
    static const Theme instance;
    return instance;
}

} // namespace ousia::ui
