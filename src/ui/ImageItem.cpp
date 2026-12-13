#include "ui/ObjectItems.h"

#include "ui/Theme.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <utility>

namespace ousia::ui {

ImageItem::ImageItem(core::Image& image, QGraphicsItem* parent)
    : CanvasObjectItem(image, parent)
    , image_(image)
{
}

void ImageItem::setImageLoader(ImageLoader loader)
{
    loader_ = std::move(loader);
    cached_.reset();
    cachedSha_.clear();
    update();
}

void ImageItem::invalidateImage()
{
    cached_.reset();
    cachedSha_.clear();
    update();
}

std::optional<QImage> ImageItem::image() const
{
    // Load through the loader only when the object names another picture.
    const std::string sha = image_.sha256;
    if (cachedSha_ != sha) {
        cached_.reset();
        cachedSha_ = sha;
        if (loader_) {
            cached_ = loader_(sha);
        }
    }
    return cached_;
}

void ImageItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    const Theme& t = theme();
    const QRectF rect = objectRect();

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const std::optional<QImage> picture = image();
    if (picture && !picture->isNull()) {
        // Fitted into the frame, keeping the aspect ratio, clipped to rounded
        // corners.
        const double scale = std::min(rect.width() / picture->width(), rect.height() / picture->height());
        const QSizeF fitted(picture->width() * scale, picture->height() * scale);
        const QRectF target(rect.center().x() - fitted.width() / 2.0, rect.center().y() - fitted.height() / 2.0,
            fitted.width(), fitted.height());
        QPainterPath clip;
        clip.addRoundedRect(rect, t.cardRadius, t.cardRadius);
        painter->setClipPath(clip);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter->drawImage(target, *picture);
    } else {
        // The placeholder: a light card with a dashed frame and a picture glyph.
        painter->setPen(Qt::NoPen);
        painter->setBrush(t.chromeFill);
        painter->drawRoundedRect(rect, t.cardRadius, t.cardRadius);
        QPen framePen(t.cardBorder, 1.0, Qt::DashLine);
        painter->setPen(framePen);
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), t.cardRadius, t.cardRadius);

        QPen glyphPen(t.handleStroke, 1.5);
        glyphPen.setCapStyle(Qt::RoundCap);
        glyphPen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(glyphPen);
        const QRectF glyph(rect.center().x() - 14.0, rect.center().y() - 11.0, 28.0, 22.0);
        painter->drawRoundedRect(glyph, 3.0, 3.0);
        painter->drawEllipse(QPointF(glyph.left() + 8.0, glyph.top() + 7.0), 2.5, 2.5);
        QPainterPath mountains;
        mountains.moveTo(glyph.left() + 3.0, glyph.bottom() - 4.0);
        mountains.lineTo(glyph.left() + 11.0, glyph.top() + 11.0);
        mountains.lineTo(glyph.left() + 16.5, glyph.bottom() - 4.0);
        mountains.lineTo(glyph.left() + 20.5, glyph.top() + 14.5);
        mountains.lineTo(glyph.left() + 25.0, glyph.bottom() - 4.0);
        painter->drawPath(mountains);
    }

    painter->restore();

    CanvasObjectItem::paint(painter, option, widget);
}

} // namespace ousia::ui
