#include "core/model/CanvasObject.h"

#include <iterator>
#include <memory>

namespace ousia::core {

namespace {

constexpr std::string_view kTypeNames[] = {"table", "query_table", "chart", "textbox", "shape", "image"};
constexpr std::string_view kBaseNames[] = {"表格", "查询表", "图表", "文本框", "形状", "图片"};

std::size_t typeIndex(ObjectType type)
{
    const auto index = static_cast<std::size_t>(type);
    return index < std::size(kTypeNames) ? index : 0;
}

} // namespace

std::string_view objectTypeName(ObjectType type)
{
    return kTypeNames[typeIndex(type)];
}

std::optional<ObjectType> parseObjectType(std::string_view name)
{
    for (std::size_t i = 0; i < std::size(kTypeNames); ++i) {
        if (kTypeNames[i] == name) {
            return static_cast<ObjectType>(i);
        }
    }
    return std::nullopt;
}

std::string_view objectBaseName(ObjectType type)
{
    return kBaseNames[typeIndex(type)];
}

CanvasObject::CanvasObject(ObjectType type, EntityId id, EntityId sheetId, std::string name)
    : type_(type), id_(id), sheetId_(sheetId), name_(std::move(name))
{
}

void CanvasObject::setBounds(Rect bounds)
{
    x_ = bounds.x;
    y_ = bounds.y;
    width_ = bounds.width;
    height_ = bounds.height;
}

void CanvasObject::copyCommonTo(CanvasObject& target) const
{
    target.x_ = x_;
    target.y_ = y_;
    target.width_ = width_;
    target.height_ = height_;
    target.rotation_ = rotation_;
    target.zIndex_ = zIndex_;
    target.locked_ = locked_;
    target.visible_ = visible_;
}

std::unique_ptr<CanvasObject> TextBox::clone() const
{
    auto copy = std::make_unique<TextBox>(id(), sheetId(), name());
    copyCommonTo(*copy);
    copy->text = text;
    copy->fontFamily = fontFamily;
    copy->fontSize = fontSize;
    copy->bold = bold;
    copy->italic = italic;
    copy->color = color;
    copy->alignment = alignment;
    copy->wrap = wrap;
    return copy;
}

Json TextBox::payload() const
{
    Json json = Json::object();
    json["text"] = text;
    if (!fontFamily.empty()) json["fontFamily"] = fontFamily;
    if (fontSize != 0.0) json["fontSize"] = fontSize;
    if (bold) json["bold"] = true;
    if (italic) json["italic"] = true;
    if (!color.empty()) json["color"] = color;
    json["alignment"] = alignment;
    if (!wrap) json["wrap"] = false;
    return json;
}

void TextBox::setPayload(const Json& json)
{
    text = json["text"].toString();
    fontFamily = json["fontFamily"].toString();
    fontSize = json["fontSize"].toDouble(0.0);
    bold = json["bold"].toBool(false);
    italic = json["italic"].toBool(false);
    color = json["color"].toString();
    alignment = json["alignment"].toString("left");
    wrap = json["wrap"].toBool(true);
}

std::unique_ptr<CanvasObject> Shape::clone() const
{
    auto copy = std::make_unique<Shape>(id(), sheetId(), name());
    copyCommonTo(*copy);
    copy->shapeKind = shapeKind;
    copy->fillColor = fillColor;
    copy->strokeColor = strokeColor;
    copy->strokeWidth = strokeWidth;
    copy->cornerRadius = cornerRadius;
    copy->text = text;
    copy->textColor = textColor;
    copy->fontSize = fontSize;
    copy->bold = bold;
    return copy;
}

Json Shape::payload() const
{
    Json json = Json::object();
    json["shapeKind"] = shapeKind;
    json["fillColor"] = fillColor;
    json["strokeColor"] = strokeColor;
    json["strokeWidth"] = strokeWidth;
    json["cornerRadius"] = cornerRadius;
    json["text"] = text;
    json["textColor"] = textColor;
    json["fontSize"] = fontSize;
    json["bold"] = bold;
    return json;
}

void Shape::setPayload(const Json& json)
{
    shapeKind = json["shapeKind"].toString("rect");
    fillColor = json["fillColor"].toString("#E8EEF7");
    strokeColor = json["strokeColor"].toString();
    strokeWidth = json["strokeWidth"].toDouble(1.0);
    cornerRadius = json["cornerRadius"].toDouble(8.0);
    text = json["text"].toString();
    textColor = json["textColor"].toString();
    fontSize = json["fontSize"].toDouble(0.0);
    bold = json["bold"].toBool(false);
}

std::unique_ptr<CanvasObject> Image::clone() const
{
    auto copy = std::make_unique<Image>(id(), sheetId(), name());
    copyCommonTo(*copy);
    copy->sha256 = sha256;
    copy->mimeType = mimeType;
    return copy;
}

Json Image::payload() const
{
    Json json = Json::object();
    json["sha256"] = sha256;
    json["mimeType"] = mimeType;
    return json;
}

void Image::setPayload(const Json& json)
{
    sha256 = json["sha256"].toString();
    mimeType = json["mimeType"].toString();
}

} // namespace ousia::core
