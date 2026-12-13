#pragma once

#include "core/model/Style.h"

#include <QAbstractButton>
#include <QColor>
#include <QPushButton>
#include <QWidget>

class QLabel;
class QSpinBox;
class QToolButton;

namespace ousia::ui {

// An on/off switch drawn as a rounded track with a knob (the mockup's toggle).
// It is a checkable button: click() flips it and emits toggled().
class SwitchButton : public QAbstractButton {
    Q_OBJECT

public:
    explicit SwitchButton(QWidget* parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
};

// A small colour swatch that opens a colour dialog when clicked.
class ColorPickButton : public QPushButton {
    Q_OBJECT

public:
    explicit ColorPickButton(QWidget* parent = nullptr);

    void setColor(const QColor& color);
    QColor color() const { return color_; }

signals:
    void colorPicked(const QColor& color);

private:
    void refreshDisplay();

    QColor color_;
};

// A painted thumbnail of one built-in table style: header band, alternating
// body rows and gridlines. Clicking it applies the style to the table.
class StyleThumbButton : public QAbstractButton {
    Q_OBJECT

public:
    StyleThumbButton(const QString& name, const core::TableTheme& preset, QWidget* parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    core::TableTheme preset_;
};

// A bold section heading ("标题行", "条件高亮").
QLabel* sectionHeading(const QString& text, QWidget* parent = nullptr);

// The 12 px grey label of a row ("label on the left, control on the right").
QLabel* fieldLabel(const QString& text, QWidget* parent = nullptr);

// Builds a "− [box] +" stepper around *box*: the container carries the two
// buttons, the spin box keeps its own object name.
QWidget* wrapStepper(QSpinBox* box, QWidget* parent = nullptr);

// A flat, small tool button used inside the panels.
QToolButton* miniButton(const QString& text, QWidget* parent = nullptr);

} // namespace ousia::ui
