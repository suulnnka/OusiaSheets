#include "ui/inspector/InspectorWidgets.h"

#include "ui/Theme.h"

#include <QAbstractSpinBox>
#include <QColorDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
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
    setFixedSize(36, 20);
}

QSize SwitchButton::sizeHint() const
{
    return {36, 20};
}

void SwitchButton::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const bool on = isChecked();
    QColor fill = on ? theme().selectionStroke : QColor("#D1D5DC");
    if (!isEnabled()) {
        fill = QColor("#E5E7EB");
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(QRectF(0.0, 0.0, width(), height()), 10.0, 10.0);

    // Subtle soft shadow + crisp white knob.
    const qreal knob = 16.0;
    const qreal margin = 2.0;
    const qreal x = on ? width() - knob - margin : margin;
    QRectF knobRect(x, (height() - knob) / 2.0, knob, knob);
    painter.setBrush(QColor(0, 0, 0, 22));
    painter.drawEllipse(knobRect.translated(0.0, 1.0));
    painter.setBrush(QColor("#FFFFFF"));
    painter.drawEllipse(knobRect);
}

// ---------------------------------------------------------------------------------------------
// ColorPickButton
// ---------------------------------------------------------------------------------------------

ColorPickButton::ColorPickButton(QWidget* parent)
    : QPushButton(parent)
{
    setMinimumWidth(84);
    setFixedHeight(26);
    setCursor(Qt::PointingHandCursor);
    setStyleSheet(
        "QPushButton { background: #FFFFFF; color: #1D2433; border: 1px solid #D2D7E0;"
        " border-radius: 6px; padding: 0px 8px; min-height: 24px; }"
        "QPushButton:hover { background: #F3F5F8; border-color: #C2C9D4; }"
        "QPushButton:pressed { background: #E8ECF2; }");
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
    QPixmap swatch(28, 28);
    swatch.setDevicePixelRatio(2.0);
    swatch.fill(Qt::transparent);
    QPainter painter(&swatch);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF r(1.0, 1.0, 12.0, 12.0);
    if (color_.isValid()) {
        painter.setBrush(color_);
        painter.setPen(QPen(QColor(0, 0, 0, 38), 0.8));
        painter.drawRoundedRect(r, 3.0, 3.0);
    } else {
        painter.setBrush(QColor("#FFFFFF"));
        painter.setPen(QPen(QColor("#C5CBD4"), 0.9));
        painter.drawRoundedRect(r, 3.0, 3.0);
        painter.setPen(QPen(QColor("#E5484D"), 1.1));
        painter.drawLine(QPointF(2.5, 11.5), QPointF(11.5, 2.5));
    }
    setIcon(QIcon(swatch));
    setIconSize(QSize(14, 14));
    setText(color_.isValid() ? color_.name(QColor::HexRgb).toUpper() : "自动");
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
    setFixedSize(72, 46);
}

QSize StyleThumbButton::sizeHint() const
{
    return {72, 46};
}

void StyleThumbButton::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const bool checked = isChecked();
    const QRectF card = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    painter.setPen(QPen(checked ? theme().selectionStroke : QColor("#D5DAE1"), checked ? 1.8 : 1.0));
    painter.setBrush(QColor("#FFFFFF"));
    painter.drawRoundedRect(card, 6.0, 6.0);

    const QRectF body = QRectF(rect()).adjusted(7.0, 7.0, -7.0, -7.0);
    QPainterPath clip;
    clip.addRoundedRect(body, 3.0, 3.0);
    painter.save();
    painter.setClipPath(clip);

    const qreal headerHeight = body.height() * 0.32;
    painter.setPen(Qt::NoPen);
    painter.setBrush(Theme::color(preset_.headerFill, QColor("#2F3E53")));
    painter.drawRect(QRectF(body.left(), body.top(), body.width(), headerHeight));

    const int rowCount = 3;
    const qreal rowHeight = (body.height() - headerHeight) / rowCount;
    for (int row = 0; row < rowCount; ++row) {
        const bool alternate = (row % 2) == 1;
        painter.setBrush(Theme::color(alternate ? preset_.alternatingFill : preset_.bodyFill, QColor("#FFFFFF")));
        painter.drawRect(QRectF(body.left(), body.top() + headerHeight + row * rowHeight, body.width(), rowHeight + 0.5));
    }

    painter.setPen(QPen(Theme::color(preset_.gridlineColor, QColor("#E6E9EF")), 0.8));
    for (int row = 1; row < rowCount; ++row) {
        const qreal y = body.top() + headerHeight + row * rowHeight;
        painter.drawLine(QPointF(body.left(), y), QPointF(body.right(), y));
    }
    painter.drawLine(QPointF(body.left() + body.width() * 0.33, body.top() + headerHeight),
        QPointF(body.left() + body.width() * 0.33, body.bottom()));
    painter.drawLine(QPointF(body.left() + body.width() * 0.66, body.top() + headerHeight),
        QPointF(body.left() + body.width() * 0.66, body.bottom()));
    painter.restore();

    painter.setPen(QPen(Theme::color(preset_.borderColor, QColor("#D5DAE1")), 0.8));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(clip);

    if (checked) {
        const QPointF badgeCenter(card.right() - 8.5, card.bottom() - 8.5);
        painter.setPen(QPen(QColor("#FFFFFF"), 1.2));
        painter.setBrush(theme().selectionStroke);
        painter.drawEllipse(badgeCenter, 6.0, 6.0);
        QPen check(QColor("#FFFFFF"), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(check);
        painter.drawLine(badgeCenter + QPointF(-2.6, 0.2), badgeCenter + QPointF(-0.6, 2.2));
        painter.drawLine(badgeCenter + QPointF(-0.6, 2.2), badgeCenter + QPointF(2.8, -2.0));
    }
}

// ---------------------------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------------------------

QLabel* sectionHeading(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    QFont font = theme().sans(theme().chromeFontSize + 1.0, QFont::DemiBold);
    label->setFont(font);
    label->setStyleSheet("color: #1D2433; padding-top: 2px;");
    return label;
}

QLabel* fieldLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setFont(theme().sans(theme().chromeFontSize + 0.5));
    label->setStyleSheet("color: #4B5563;");
    return label;
}

QToolButton* miniButton(const QString& text, QWidget* parent)
{
    auto* button = new QToolButton(parent);
    button->setText(text);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setFont(theme().sans(theme().chromeFontSize));
    button->setMinimumHeight(24);
    button->setStyleSheet(
        "QToolButton { background: #FFFFFF; color: #374151; border: 1px solid #D5DAE1; border-radius: 5px; padding: 2px 5px; }"
        "QToolButton:hover { background: #F1F3F6; border-color: #C2C9D4; }"
        "QToolButton:pressed { background: #E4E8EE; }");
    return button;
}

QWidget* wrapStepper(QSpinBox* box, QWidget* parent)
{
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);

    auto* container = new QWidget(parent);
    auto* layout = new QHBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    auto* minus = new QToolButton(container);
    minus->setObjectName("stepperBtn");
    minus->setText("−");
    minus->setFont(theme().sans(14.0));
    minus->setFocusPolicy(Qt::NoFocus);
    minus->setCursor(Qt::PointingHandCursor);
    layout->addWidget(minus);
    layout->addWidget(box, 1);
    auto* plus = new QToolButton(container);
    plus->setObjectName("stepperBtn");
    plus->setText("+");
    plus->setFont(theme().sans(14.0));
    plus->setFocusPolicy(Qt::NoFocus);
    plus->setCursor(Qt::PointingHandCursor);
    layout->addWidget(plus);

    const auto step = [box](int direction) {
        box->setFocus(Qt::MouseFocusReason);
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
