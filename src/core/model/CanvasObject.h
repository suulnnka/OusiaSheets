#pragma once

#include "core/json/Json.h"
#include "core/types/EntityId.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace ousia::core {

// canvas_objects.obj_type
enum class ObjectType : std::int8_t { Table, QueryTable, Chart, TextBox, Shape, Image };

std::string_view objectTypeName(ObjectType type);
std::optional<ObjectType> parseObjectType(std::string_view name);
// Base for default names of newly created objects ("表格", "图表", ...).
std::string_view objectBaseName(ObjectType type);

struct Rect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;

    double right() const { return x + width; }
    double bottom() const { return y + height; }
    bool contains(double px, double py) const { return px >= x && py >= y && px < right() && py < bottom(); }
    bool isValid() const { return width > 0.0 && height > 0.0; }
    friend bool operator==(const Rect&, const Rect&) = default;
};

// Base class of everything placed on a sheet canvas. Geometry and common
// fields map to canvas_objects columns; type-specific extras either live in a
// dedicated table (tables, query_tables, charts) or in payload_json.
//
// Setters change memory only. Every user-driven change has to go through a
// DocumentModel method (or be reported with DocumentModel::note*) so that it
// is persisted, announced to the UI and undoable.
class CanvasObject {
public:
    CanvasObject(ObjectType type, EntityId id, EntityId sheetId, std::string name);
    virtual ~CanvasObject() = default;

    CanvasObject(const CanvasObject&) = delete;
    CanvasObject& operator=(const CanvasObject&) = delete;

    ObjectType type() const { return type_; }
    EntityId id() const { return id_; }
    void setId(EntityId id) { id_ = id; }
    EntityId sheetId() const { return sheetId_; }
    void setSheetId(EntityId sheetId) { sheetId_ = sheetId; }

    const std::string& name() const { return name_; }
    void setName(std::string name) { name_ = std::move(name); }

    double x() const { return x_; }
    double y() const { return y_; }
    double width() const { return width_; }
    double height() const { return height_; }
    Rect bounds() const { return Rect{x_, y_, width_, height_}; }
    void setBounds(Rect bounds);
    void moveBy(double dx, double dy) { x_ += dx; y_ += dy; }

    double rotation() const { return rotation_; }
    void setRotation(double degrees) { rotation_ = degrees; }
    int zIndex() const { return zIndex_; }
    void setZIndex(int index) { zIndex_ = index; }
    bool isLocked() const { return locked_; }
    void setLocked(bool locked) { locked_ = locked; }
    bool isVisible() const { return visible_; }
    void setVisible(bool visible) { visible_ = visible; }

    // Text that represents the object (table name, chart title, text box text).
    virtual std::string displayText() const { return name_; }
    // Type-specific extras persisted in canvas_objects.payload_json.
    virtual Json payload() const { return Json::object(); }
    virtual void setPayload(const Json& /*json*/) {}
    // Brings width/height in line with the object's own content (tables).
    virtual void syncBounds() {}

    // Deep copy including type-specific content (cells, results, payloads).
    virtual std::unique_ptr<CanvasObject> clone() const = 0;

protected:
    // Copies the common fields onto a freshly constructed clone.
    void copyCommonTo(CanvasObject& target) const;

private:
    ObjectType type_;
    EntityId id_;
    EntityId sheetId_;
    std::string name_;
    double x_ = 0.0;
    double y_ = 0.0;
    double width_ = 300.0;
    double height_ = 200.0;
    double rotation_ = 0.0;
    int zIndex_ = 0;
    bool locked_ = false;
    bool visible_ = true;
};

// Plain text box.
class TextBox : public CanvasObject {
public:
    TextBox(EntityId id, EntityId sheetId, std::string name)
        : CanvasObject(ObjectType::TextBox, id, sheetId, std::move(name))
    {
    }

    std::string text;
    std::string fontFamily;
    double fontSize = 0.0; // 0: document default
    bool bold = false;
    bool italic = false;
    std::string color;
    std::string alignment = "left"; // left | center | right
    bool wrap = true;

    std::string displayText() const override { return text; }
    Json payload() const override;
    void setPayload(const Json& json) override;
    std::unique_ptr<CanvasObject> clone() const override;
};

// Vector shape with optional caption.
class Shape : public CanvasObject {
public:
    Shape(EntityId id, EntityId sheetId, std::string name)
        : CanvasObject(ObjectType::Shape, id, sheetId, std::move(name))
    {
    }

    // rect | rounded_rect | ellipse | triangle | diamond | arrow | line | star
    std::string shapeKind = "rect";
    std::string fillColor = "#E8EEF7";
    std::string strokeColor;
    double strokeWidth = 1.0;
    double cornerRadius = 8.0;
    std::string text;
    std::string textColor;
    double fontSize = 0.0;
    bool bold = false;

    std::string displayText() const override { return text; }
    Json payload() const override;
    void setPayload(const Json& json) override;
    std::unique_ptr<CanvasObject> clone() const override;
};

// Embedded picture. The bytes live in media_assets, keyed by sha256.
class Image : public CanvasObject {
public:
    Image(EntityId id, EntityId sheetId, std::string name)
        : CanvasObject(ObjectType::Image, id, sheetId, std::move(name))
    {
    }

    std::string sha256;
    std::string mimeType;

    Json payload() const override;
    void setPayload(const Json& json) override;
    std::unique_ptr<CanvasObject> clone() const override;
};

} // namespace ousia::core
