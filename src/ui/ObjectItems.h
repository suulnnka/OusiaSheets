#pragma once

#include "ui/CanvasObjectItem.h"

#include <QImage>

#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace ousia::core {
class Chart;
class DocumentModel;
class Image;
class Shape;
class TextBox;
} // namespace ousia::core

namespace ousia::ui {

// A chart bound to a cell region: a card with the title and the vector chart
// (doc 02 section 3.5). The data is read from the document when painted, so
// an edit in the source table shows at the next repaint.
class ChartItem : public CanvasObjectItem {
    Q_OBJECT

public:
    ChartItem(core::Chart& chart, const core::DocumentModel& document, QGraphicsItem* parent = nullptr);
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

private:
    core::Chart& chart_;
    const core::DocumentModel& document_;
};

// A text box: plain or wrapped text with alignment, font, colour and style.
class TextBoxItem : public CanvasObjectItem {
    Q_OBJECT

public:
    explicit TextBoxItem(core::TextBox& text, QGraphicsItem* parent = nullptr);
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

private:
    core::TextBox& text_;
};

// A vector shape with an optional caption.
class ShapeItem : public CanvasObjectItem {
    Q_OBJECT

public:
    explicit ShapeItem(core::Shape& shape, QGraphicsItem* parent = nullptr);
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

    // The path of a shape kind ("rect", "rounded_rect", "ellipse", "triangle",
    // "diamond", "arrow", "line", "star") in *rect*; an empty path for an
    // unknown kind.
    static QPainterPath shapePath(std::string_view kind, const QRectF& rect, double cornerRadius);

private:
    core::Shape& shape_;
};

// A picture from the media store, fitted into its frame.
class ImageItem : public CanvasObjectItem {
    Q_OBJECT

public:
    // Returns the decoded picture for a content hash, nullopt when it is not available.
    using ImageLoader = std::function<std::optional<QImage>(std::string_view sha256)>;

    explicit ImageItem(core::Image& image, QGraphicsItem* parent = nullptr);
    // Without a loader the item shows a placeholder frame.
    void setImageLoader(ImageLoader loader);
    // Drops the cached picture (the object now names another one).
    void invalidateImage();
    std::optional<QImage> image() const;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

private:
    core::Image& image_;
    ImageLoader loader_;
    mutable std::optional<QImage> cached_;
    mutable std::string cachedSha_;
};

// The item for one canvas object: a TableGraphicsItem for a table or a query
// table, the matching CanvasObjectItem for everything else.
std::unique_ptr<QGraphicsItem> createCanvasItem(const core::DocumentModel& document, core::CanvasObject& object,
    QGraphicsItem* parent = nullptr);

} // namespace ousia::ui
