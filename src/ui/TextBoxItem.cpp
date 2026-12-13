#include "ui/ObjectItems.h"

#include "ui/Theme.h"

#include <QPainter>

namespace ousia::ui {

namespace {

constexpr double kTextBoxPadding = 12.0;

} // namespace

TextBoxItem::TextBoxItem(core::TextBox& text, QGraphicsItem* parent)
    : CanvasObjectItem(text, parent)
    , text_(text)
{
}

void TextBoxItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    const Theme& t = theme();
    const QString body = QString::fromStdString(text_.text);

    if (!body.isEmpty()) {
        QFont font(text_.fontFamily.empty() ? t.sansFamily() : QString::fromStdString(text_.fontFamily));
        font.setPointSizeF(text_.fontSize > 0.0 ? text_.fontSize : t.baseFontSize);
        font.setBold(text_.bold);
        font.setItalic(text_.italic);

        Qt::Alignment alignment = Qt::AlignLeft;
        if (text_.alignment == "center") {
            alignment = Qt::AlignHCenter;
        } else if (text_.alignment == "right") {
            alignment = Qt::AlignRight;
        }

        const int flags = alignment | Qt::AlignVCenter | (text_.wrap ? static_cast<int>(Qt::TextWordWrap) : 0);
        const QRectF inner = objectRect().adjusted(kTextBoxPadding, kTextBoxPadding, -kTextBoxPadding, -kTextBoxPadding);
        if (inner.width() > 0.0 && inner.height() > 0.0) {
            painter->save();
            painter->setFont(font);
            painter->setPen(QPen(Theme::color(text_.color, t.titleText)));
            painter->drawText(inner, flags, body);
            painter->restore();
        }
    }

    CanvasObjectItem::paint(painter, option, widget);
}

} // namespace ousia::ui
