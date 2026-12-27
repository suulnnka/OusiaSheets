#pragma once

#include <QColor>
#include <QFont>
#include <QString>
#include <QVector>

namespace ousia::ui {

// The shared look of the application: everything that does not belong to a
// single table's own core::TableTheme. Colours follow the mockup in
// docs/assets: a light grey dotted canvas on which white rounded cards sit,
// dark header bands and a blue selection.
struct Theme {
    // ---- canvas -----------------------------------------------------------------------
    QColor canvasBackground{"#F2F3F5"};
    QColor canvasDot{"#D4D8DF"};
    double canvasDotSpacing = 18.0;
    double canvasDotRadius = 1.0;

    // ---- surfaces and chrome ----------------------------------------------------------
    QColor surface{"#FFFFFF"};
    QColor subtleSurface{"#F6F7F9"};
    QColor hairline{"#E2E5EB"};
    QColor accent{"#2F7CF6"};
    QColor accentSoft{"#E8F1FE"};
    QColor accentHover{"#1E6CE8"};
    QColor mutedText{"#6B7280"};

    // ---- cards: tables, charts, text boxes, shapes and pictures -------------------------
    QColor cardFill{"#FFFFFF"};
    QColor cardBorder{"#E1E4EA"};
    double cardRadius = 10.0;
    // Soft shadow under a card: colour, blur and vertical offset.
    QColor cardShadow{QColor(29, 36, 51, 18)};
    double cardShadowBlur = 18.0;
    double cardShadowOffset = 4.0;

    // ---- chrome of the active table: name, row and column tabs, handles ---------------
    QColor chromeFill{"#F7F8FA"};
    QColor chromeText{"#6B7280"};
    QColor chromeBorder{"#D5DAE1"};
    // The row and column tabs of a hovered or active table. They float over
    // the canvas, detached from the table, so they are a shade darker than it.
    QColor tabFill{"#E3E6EB"};
    QColor tabBorder{"#C9CFD8"};
    // The tab of a selected row or column.
    QColor chromeSelectedFill{"#DCEBFF"};
    QColor titleText{"#1D2433"};
    QColor handleFill{"#FFFFFF"};
    QColor handleStroke{"#9AA3B2"};
    QColor handleGlyph{"#4B5563"};
    QColor handleHoverStroke{"#2F7CF6"};
    // The "SQL" badge of a query table and its refresh mark.
    QColor sqlBadge{"#6D5CE7"};

    // ---- selection and overlays --------------------------------------------------------
    QColor selectionStroke{"#2F7CF6"};
    // Selection fill is translucent: the cells underneath stay readable.
    QColor selectionFill{QColor(47, 124, 246, 46)};
    QColor activeCellStroke{"#2F7CF6"};
    QColor autofillHandle{"#FFC93C"};
    QColor errorBadge{"#E5484D"};
    QColor errorText{"#C62828"};
    // A cell of a formula column whose value is still being computed.
    QColor pendingGlow{"#F5A524"};
    // The fx badge in the strip cell of a formula column.
    QColor formulaBadgeFill{"#E6EBF5"};
    QColor formulaMark{"#5B6B94"};
    QColor smartGuide{"#FFB300"};
    QColor spacingGuide{"#26A69A"};
    QColor dropIndicator{"#2F7CF6"};
    // Rubber band on the empty canvas.
    QColor rubberBand{QColor(47, 124, 246, 40)};
    QColor objectSelection{"#2F7CF6"};
    QColor objectHandle{"#FFFFFF"};

    // Formula reference boxes and pills: one colour per reference of the
    // formula being edited.
    QVector<QColor> referenceColors{QColor("#2F7CF6"), QColor("#22A06B"), QColor("#E08A1E"),
        QColor("#8E5CE6"), QColor("#D9538C"), QColor("#14A0B8"), QColor("#C2603C"), QColor("#6B8E23")};

    // ---- text -----------------------------------------------------------------------------
    double baseFontSize = 13.0;
    double cellFontSize = 13.0;
    double chromeFontSize = 11.5;
    double titleFontSize = 14.0;
    double chartFontSize = 12.0;

    // A sans-serif that covers Chinese; Inter when it is installed.
    QString sansFamily() const;
    QString monospaceFamily() const;
    QFont sans(double size = 0.0, QFont::Weight weight = QFont::Normal) const;
    QFont monospace(double size = 0.0) const;

    // A colour from "#RRGGBB"; *fallback* when the text is empty or malformed.
    static QColor color(std::string_view text, const QColor& fallback);

    // Chart series, in order.
    static const QVector<QColor>& chartPalette();

    // Application-wide light QSS inspired by Apple Numbers.
    QString appStyleSheet() const;
};

// The one theme of the process.
const Theme& theme();

} // namespace ousia::ui
