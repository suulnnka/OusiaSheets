#include "ui/inspector/InspectorWidgets.h"

#include "ui/Theme.h"

#include <QColorDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace ousia::ui {

// ---------------------------------------------------------------------------------------------
// SwitchButton
// ---------------------------------------------------------------------------------------------

SwitchButton::SwitchButton(QWidget* parent)
    : QAbstractButton(parent)
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(38, 20);
}

QSize SwitchButton::sizeHint() const
{
    return {38, 20};
}

void SwitchButton::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const bool on = isChecked();
    QColor fill = on ? theme().selectionStroke : QColor("#C9CED8");
    if (!isEnabled()) {
        fill = QColor("#E2E5EB");
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(rect(), 10, 10);

    // The knob sits right when the switch is on.
    const qreal knob = 14.0;
    const qreal margin = 3.0;
    const qreal x = on ? width() - knob - margin : margin;
    QRectF knobRect(x, (height() - knob) / 2.0, knob, knob);
    painter.setBrush(QColor("#FFFFFF"));
    painter.drawEllipse(knobRect);
}

// ---------------------------------------------------------------------------------------------
// ColorPickButton
// ---------------------------------------------------------------------------------------------

ColorPickButton::ColorPickButton(QWidget* parent)
    : QPushButton(parent)
{
    setFixedSize(64, 22);
    connect(this, &QPushButton::clicked, this, [this] {
        const QColor chosen = QColorDialog::getColor(color_, this, "选择颜色", QColorDialog::ShowAlphaChannel);
        if (chosen.isValid()) {
            setColor(chosen);
            emit colorPicked(chosen);
        }
    });
    refreshDisplay();
}

void ColorPickButton::setColor(const QColor& color)
{
    color_ = color;
    refreshDisplay();
}

void ColorPickButton::refreshDisplay()
{
    QPixmap swatch(14, 14);
    swatch.fill(color_.isValid() ? color_ : QColor("#FFFFFF"));
    if (!color_.isValid()) {
        QPainter painter(&swatch);
        painter.setPen(QColor("#B9BFCB"));
        painter.drawLine(0, 13, 13, 0);
    }
    setIcon(QIcon(swatch));
    setText(color_.isValid() ? color_.name(QColor::HexRgb) : "自动");
}

// ---------------------------------------------------------------------------------------------
// StyleThumbButton
// ---------------------------------------------------------------------------------------------

StyleThumbButton::StyleThumbButton(const QString& name, const core::TableTheme& preset, QWidget* parent)
    : QAbstractButton(parent)
    , preset_(preset)
{
    setCheckable(true);
    setToolTip(name);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(56, 38);
}

QSize StyleThumbButton::sizeHint() const
{
    return {56, 38};
}

void StyleThumbButton::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // The card of the thumbnail.
    painter.setPen(QColor(isChecked() ? theme().selectionStroke.name() : "#D5DAE1"));
    painter.setBrush(QColor("#FFFFFF"));
    painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 4, 4);

    const QRectF body = rect().adjusted(7, 6, -7, -6);
    const qreal headerHeight = body.height() * 0.34;

    // Header band.
    painter.setPen(Qt::NoPen);
    painter.setBrush(Theme::color(preset_.headerFill, QColor("#2F3E53")));
    painter.drawRect(QRectF(body.left(), body.top(), body.width(), headerHeight));

    // Body rows, alternating.
    const int rowCount = 3;
    const qreal rowHeight = (body.height() - headerHeight) / rowCount;
    for (int row = 0; row < rowCount; ++row) {
        const bool alternate = (row % 2) == 1;
        painter.setBrush(Theme::color(alternate ? preset_.alternatingFill : preset_.bodyFill, QColor("#FFFFFF")));
        painter.drawRect(QRectF(body.left(), body.top() + headerHeight + row * rowHeight, body.width(), rowHeight + 0.5));
    }

    // Gridlines.
    painter.setPen(QPen(Theme::color(preset_.gridlineColor, QColor("#E6E9EF")), 1.0));
    painter.setBrush(Qt::NoBrush);
    for (int row = 1; row < rowCount; ++row) {
        const qreal y = body.top() + headerHeight + row * rowHeight;
        painter.drawLine(QPointF(body.left(), y), QPointF(body.right(), y));
    }
    painter.drawLine(QPointF(body.left() + body.width() * 0.33, body.top() + headerHeight),
        QPointF(body.left() + body.width() * 0.33, body.bottom()));
    painter.drawLine(QPointF(body.left() + body.width() * 0.66, body.top() + headerHeight),
        QPointF(body.left() + body.width() * 0.66, body.bottom()));
}

// ---------------------------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------------------------

QLabel* sectionHeading(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    QFont font = theme().sans(theme().baseFontSize, QFont::DemiBold);
    label->setFont(font);
    label->setStyleSheet("color: #1D2433;");
    return label;
}

QLabel* fieldLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setFont(theme().sans(theme().chromeFontSize + 0.5));
    label->setStyleSheet("color: #3D4657;");
    return label;
}

QToolButton* miniButton(const QString& text, QWidget* parent)
{
    auto* button = new QToolButton(parent);
    button->setText(text);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setFont(theme().sans(theme().chromeFontSize + 0.5));
    button->setMinimumHeight(22);
    return button;
}

QWidget* wrapStepper(QSpinBox* box, QWidget* parent)
{
    auto* container = new QWidget(parent);
    auto* layout = new QHBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);

    auto* minus = new QToolButton(container);
    minus->setText("−");
    minus->setAutoRaise(true);
    minus->setFont(theme().sans(13.0));
    minus->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(minus);
    layout->addWidget(box, 1);
    auto* plus = new QToolButton(container);
    plus->setText("+");
    plus->setAutoRaise(true);
    plus->setFont(theme().sans(13.0));
    plus->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(plus);

    const auto step = [box](int direction) {
        box->setFocus(Qt::MouseFocusReason); // the arrows of the spin box step as well
        if (direction > 0) {
            box->stepUp();
        } else {
            box->stepDown();
        }
        box->clearFocus();
    };
    QObject::connect(minus, &QToolButton::clicked, container, [step] { step(-1); });
    QObject::connect(plus, &QToolButton::clicked, container, [step] { step(1); });
    return container;
}

} // namespace ousia::ui
