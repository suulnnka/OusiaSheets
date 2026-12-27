#include "ui/Theme.h"

#include <QFontDatabase>
#include <QFontInfo>
#include <QResource>
#include <QStringList>
#include <QVector>

static void ensureUiIconsRegistered()
{
    Q_INIT_RESOURCE(ui_icons);
}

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
        QColor("#6EA4E8"), QColor("#6CCBBE"), QColor("#4C7899"), QColor("#F0B45A"),
        QColor("#A992EB"), QColor("#EC8FA7"), QColor("#68BFD4"), QColor("#D59B6A"),
    };
    return palette;
}

QString Theme::appStyleSheet() const
{
    ensureUiIconsRegistered();
    return QStringLiteral(R"QSS(
        /* ---- base window and menu chrome ---- */
        QMainWindow {
            background: #F6F7F9;
            color: #1D2433;
        }
        QMenuBar {
            background: #FFFFFF;
            color: #1D2433;
            border-bottom: 1px solid #EAECEF;
            padding: 2px 6px;
        }
        QMenuBar::item {
            background: transparent;
            padding: 4px 10px;
            border-radius: 5px;
        }
        QMenuBar::item:selected {
            background: #EDF1F6;
            color: #1D2433;
        }
        QMenuBar::item:pressed {
            background: #E2EAF8;
            color: #1D5BD6;
        }
        QMenu {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #D9DDE5;
            border-radius: 8px;
            padding: 5px;
        }
        QMenu::item {
            padding: 5px 22px 5px 12px;
            border-radius: 5px;
            margin: 1px 0;
        }
        QMenu::item:selected {
            background: #2F7CF6;
            color: #FFFFFF;
        }
        QMenu::item:disabled {
            color: #A0A7B4;
        }
        QMenu::separator {
            height: 1px;
            background: #EBEEF2;
            margin: 4px 8px;
        }

        /* ---- toolbar ---- */
        QToolBar#toolbar {
            background: #FFFFFF;
            border: none;
            border-bottom: 1px solid #E4E7EC;
            spacing: 6px;
            padding: 4px 10px;
        }
        QToolBar#toolbar QToolButton {
            background: transparent;
            color: #374151;
            border: 1px solid transparent;
            border-radius: 8px;
            padding: 4px 8px;
            font-size: 11.5px;
        }
        QToolBar#toolbar QToolButton:hover {
            background: #F1F3F6;
            color: #1D2433;
        }
        QToolBar#toolbar QToolButton:pressed {
            background: #E6EAF0;
        }
        QToolBar#toolbar QToolButton:checked {
            background: #E8F1FE;
            border: 1px solid #C5DCFC;
            color: #1D5BD6;
        }

        /* ---- splitters ---- */
        QSplitter::handle {
            background: #E2E5EB;
        }
        QSplitter::handle:horizontal {
            width: 1px;
        }
        QSplitter::handle:vertical {
            height: 1px;
        }

        /* ---- status / summary bar ---- */
        QStatusBar {
            background: #FAFAFC;
            border-top: 1px solid #E2E5EB;
            color: #4B5563;
            padding: 0 8px;
            min-height: 28px;
        }
        QStatusBar::item {
            border: none;
        }
        QStatusBar QLabel {
            color: #4B5563;
            font-size: 12px;
            padding: 0 6px;
        }
        QStatusBar QLabel#pendingMark {
            color: #B45309;
            background: #FEF3C7;
            border-radius: 9px;
            padding: 1px 8px;
            margin: 3px 4px;
        }
        QStatusBar QToolButton {
            background: transparent;
            color: #374151;
            border: none;
            border-radius: 5px;
            padding: 2px 7px;
            font-size: 12px;
        }
        QStatusBar QToolButton:hover {
            background: #ECEEF2;
            color: #1D2433;
        }
        QStatusBar QToolButton#zoomLabel {
            font-weight: 600;
            color: #1D2433;
            min-width: 44px;
        }

        /* ---- zoom slider ---- */
        QSlider#zoomSlider::groove:horizontal {
            height: 4px;
            background: #DCE0E7;
            border-radius: 2px;
        }
        QSlider#zoomSlider::sub-page:horizontal {
            height: 4px;
            background: #2F7CF6;
            border-radius: 2px;
        }
        QSlider#zoomSlider::handle:horizontal {
            background: #FFFFFF;
            border: 1.5px solid #BFC6D1;
            width: 14px;
            height: 14px;
            margin: -6px 0;
            border-radius: 8px;
        }
        QSlider#zoomSlider::handle:horizontal:hover {
            border-color: #2F7CF6;
        }

        /* ---- sheet tab bar ---- */
        QWidget#sheetTabs {
            background: #F4F5F7;
            border-bottom: 1px solid #E2E5EB;
        }
        QToolButton#newSheetButton {
            background: transparent;
            color: #4B5563;
            border: none;
            border-right: 1px solid #E2E5EB;
            border-bottom: 1px solid #E2E5EB;
            border-radius: 0;
            font-size: 17px;
            font-weight: 400;
        }
        QToolButton#newSheetButton:hover {
            background: #E8EBF0;
            color: #1D2433;
        }

        /* ---- inspector chrome ---- */
        QWidget#inspectorPane {
            background: #F9FAFB;
            border-left: 1px solid #E2E5EB;
        }
        QTabWidget#mainTabs::pane {
            border: none;
            border-top: 1px solid #E6E8ED;
            background: #F9FAFB;
        }
        QTabWidget#mainTabs QTabBar {
            background: #FFFFFF;
            qproperty-drawBase: 0;
        }
        QTabWidget#mainTabs QTabBar::tab {
            background: #FFFFFF;
            color: #6B7280;
            border: none;
            border-bottom: 2px solid transparent;
            padding: 9px 14px;
            margin: 0;
            font-weight: 500;
            min-width: 58px;
        }
        QTabWidget#mainTabs QTabBar::tab:hover {
            color: #1D2433;
            background: #F7F8FA;
        }
        QTabWidget#mainTabs QTabBar::tab:selected {
            color: #2F7CF6;
            border-bottom: 2px solid #2F7CF6;
            font-weight: 600;
        }
        QWidget#subTabBar {
            background: #ECEDF0;
            border-radius: 7px;
            padding: 2px;
        }
        QWidget#subTabBar QToolButton {
            background: transparent;
            color: #4B5563;
            border: 1px solid transparent;
            border-radius: 5px;
            padding: 4px 2px;
            min-width: 0;
            font-weight: 500;
        }
        QWidget#subTabBar QToolButton:hover {
            color: #1D2433;
        }
        QWidget#subTabBar QToolButton:checked {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #E1E4EA;
            font-weight: 600;
        }
        QWidget#inspectorPane QPushButton {
            padding: 4px 8px;
        }
        QWidget#inspectorPane QComboBox {
            min-width: 0;
        }
        QScrollArea {
            background: transparent;
            border: none;
        }
        QScrollArea > QWidget > QWidget {
            background: transparent;
        }

        /* ---- inputs, combos, spinboxes ---- */
        QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #D5DAE1;
            border-radius: 6px;
            padding: 3px 7px;
            min-height: 22px;
            selection-background-color: #CFE2FE;
            selection-color: #1D2433;
        }
        QLineEdit:hover, QComboBox:hover, QSpinBox:hover, QDoubleSpinBox:hover {
            border-color: #BCC4D0;
        }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {
            border-color: #2F7CF6;
        }
        QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled {
            background: #F1F3F6;
            color: #9AA3B2;
            border-color: #E2E5EB;
        }
        QSpinBox, QDoubleSpinBox {
            padding: 3px 20px 3px 7px;
        }
        QSpinBox::up-button, QDoubleSpinBox::up-button {
            subcontrol-origin: border;
            subcontrol-position: top right;
            width: 18px;
            margin: 1px 1px 0 0;
            border: none;
            border-left: 1px solid #E2E5EB;
            border-top-right-radius: 5px;
            background: transparent;
        }
        QSpinBox::down-button, QDoubleSpinBox::down-button {
            subcontrol-origin: border;
            subcontrol-position: bottom right;
            width: 18px;
            margin: 0 1px 1px 0;
            border: none;
            border-left: 1px solid #E2E5EB;
            border-top: 1px solid #ECEFF4;
            border-bottom-right-radius: 5px;
            background: transparent;
        }
        QSpinBox::up-button:hover, QDoubleSpinBox::up-button:hover,
        QSpinBox::down-button:hover, QDoubleSpinBox::down-button:hover {
            background: #EFF2F6;
        }
        QSpinBox::up-button:pressed, QDoubleSpinBox::up-button:pressed,
        QSpinBox::down-button:pressed, QDoubleSpinBox::down-button:pressed {
            background: #E2E6ED;
        }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {
            image: url(:/ousia/ui/spin-up.png);
            width: 8px;
            height: 8px;
        }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {
            image: url(:/ousia/ui/spin-down.png);
            width: 8px;
            height: 8px;
        }
        QSpinBox::up-arrow:disabled, QDoubleSpinBox::up-arrow:disabled {
            image: url(:/ousia/ui/spin-up-disabled.png);
        }
        QSpinBox::down-arrow:disabled, QDoubleSpinBox::down-arrow:disabled {
            image: url(:/ousia/ui/spin-down-disabled.png);
        }
        QComboBox::drop-down {
            border: none;
            width: 20px;
        }
        QComboBox::down-arrow {
            image: url(:/ousia/ui/combo-down.png);
            width: 8px;
            height: 8px;
        }
        QComboBox::down-arrow:disabled {
            image: url(:/ousia/ui/combo-down-disabled.png);
        }
        QComboBox QAbstractItemView {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #D5DAE1;
            border-radius: 6px;
            padding: 3px;
            outline: none;
            selection-background-color: #2F7CF6;
            selection-color: #FFFFFF;
        }
        QPlainTextEdit {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #D5DAE1;
            border-radius: 7px;
            padding: 4px;
            selection-background-color: #CFE2FE;
            selection-color: #1D2433;
        }
        QPlainTextEdit:focus {
            border-color: #2F7CF6;
        }

        /* ---- buttons ---- */
        QPushButton {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #D2D7E0;
            border-radius: 6px;
            padding: 4px 12px;
            min-height: 20px;
            font-weight: 500;
        }
        QPushButton:hover {
            background: #F3F5F8;
            border-color: #C2C9D4;
        }
        QPushButton:pressed {
            background: #E8ECF2;
        }
        QPushButton:disabled {
            background: #F4F5F7;
            color: #A0A7B4;
            border-color: #E4E7EC;
        }
        QPushButton#runButton,
        QPushButton#saveButton,
        QPushButton#columnFormulaEditButton,
        QPushButton#sortApplyButton,
        QPushButton#filterApplyButton,
        QPushButton#ruleSaveButton,
        QPushButton#queryRunButton {
            background: #2F7CF6;
            color: #FFFFFF;
            border: 1px solid #266DE0;
            font-weight: 600;
        }
        QPushButton#runButton:hover,
        QPushButton#saveButton:hover,
        QPushButton#columnFormulaEditButton:hover,
        QPushButton#sortApplyButton:hover,
        QPushButton#filterApplyButton:hover,
        QPushButton#ruleSaveButton:hover,
        QPushButton#queryRunButton:hover {
            background: #216DE8;
        }
        QPushButton#runButton:pressed,
        QPushButton#saveButton:pressed,
        QPushButton#columnFormulaEditButton:pressed,
        QPushButton#sortApplyButton:pressed,
        QPushButton#filterApplyButton:pressed,
        QPushButton#ruleSaveButton:pressed,
        QPushButton#queryRunButton:pressed {
            background: #1B5FCC;
        }
        QPushButton#runButton:disabled,
        QPushButton#saveButton:disabled,
        QPushButton#columnFormulaEditButton:disabled,
        QPushButton#sortApplyButton:disabled,
        QPushButton#filterApplyButton:disabled,
        QPushButton#ruleSaveButton:disabled,
        QPushButton#queryRunButton:disabled {
            background: #E5E9F0;
            color: #9AA3B2;
            border-color: #D5DAE1;
        }
        QPushButton#deleteModuleButton,
        QPushButton#queryDeleteButton {
            color: #C62828;
        }
        QPushButton#deleteModuleButton:hover,
        QPushButton#queryDeleteButton:hover {
            background: #FEECEC;
            border-color: #F5C2C2;
        }

        /* ---- compact tool buttons in inspector ---- */
        QToolButton#boldToggle,
        QToolButton#italicToggle,
        QToolButton#underlineToggle,
        QToolButton#strikeToggle {
            background: #FFFFFF;
            color: #374151;
            border: 1px solid #D5DAE1;
            border-radius: 5px;
        }
        QToolButton#boldToggle:hover,
        QToolButton#italicToggle:hover,
        QToolButton#underlineToggle:hover,
        QToolButton#strikeToggle:hover {
            background: #F1F3F6;
        }
        QToolButton#boldToggle:checked,
        QToolButton#italicToggle:checked,
        QToolButton#underlineToggle:checked,
        QToolButton#strikeToggle:checked {
            background: #E8F1FE;
            color: #1D5BD6;
            border-color: #9BC0FA;
        }
        QToolButton#stepperBtn {
            background: #FFFFFF;
            color: #374151;
            border: 1px solid #D5DAE1;
            border-radius: 5px;
            min-width: 24px;
            min-height: 24px;
            font-weight: 600;
        }
        QToolButton#stepperBtn:hover {
            background: #F1F3F6;
            border-color: #C2C9D4;
        }
        QToolButton#stepperBtn:pressed {
            background: #E4E8EE;
        }

        /* ---- lists, trees and tables ---- */
        QListWidget, QTreeWidget, QTableWidget {
            background: #FFFFFF;
            color: #1D2433;
            border: 1px solid #E1E4EA;
            border-radius: 7px;
            outline: none;
            alternate-background-color: #F8F9FB;
        }
        QListWidget::item, QTreeWidget::item {
            padding: 4px 8px;
            border-radius: 5px;
            margin: 1px 2px;
        }
        QListWidget::item:hover, QTreeWidget::item:hover {
            background: #F2F4F7;
        }
        QListWidget::item:selected, QTreeWidget::item:selected {
            background: #E8F1FE;
            color: #1D5BD6;
        }
        QHeaderView::section {
            background: #F5F6F8;
            color: #4B5563;
            border: none;
            border-right: 1px solid #E6E9EF;
            border-bottom: 1px solid #E2E5EB;
            padding: 5px 8px;
            font-weight: 600;
        }
        QTableWidget::item {
            padding: 4px 8px;
            border-bottom: 1px solid #EFF1F5;
        }

        /* ---- subtle modern scrollbars ---- */
        QScrollBar:vertical {
            background: transparent;
            width: 8px;
            margin: 2px;
        }
        QScrollBar::handle:vertical {
            background: rgba(107, 114, 128, 0.35);
            border-radius: 4px;
            min-height: 24px;
        }
        QScrollBar::handle:vertical:hover {
            background: rgba(107, 114, 128, 0.55);
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
            background: transparent;
            height: 0;
        }
        QScrollBar:horizontal {
            background: transparent;
            height: 8px;
            margin: 2px;
        }
        QScrollBar::handle:horizontal {
            background: rgba(107, 114, 128, 0.35);
            border-radius: 4px;
            min-width: 24px;
        }
        QScrollBar::handle:horizontal:hover {
            background: rgba(107, 114, 128, 0.55);
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal,
        QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
            background: transparent;
            width: 0;
        }

        /* ---- dialogs & canvas view ---- */
        QGraphicsView#canvasView {
            border: none;
            background: #F2F3F5;
        }
        QToolTip {
            background: #1D2433;
            color: #FFFFFF;
            border: none;
            border-radius: 5px;
            padding: 4px 8px;
        }
        QDialog {
            background: #F9FAFB;
        }
        QCheckBox {
            spacing: 6px;
            color: #374151;
        }
    )QSS");
}

const Theme& theme()
{
    static const Theme instance;
    return instance;
}

} // namespace ousia::ui
