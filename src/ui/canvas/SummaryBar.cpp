#include "ui/canvas/SummaryBar.h"

#include "app/DocumentSession.h"
#include "core/types/ErrorCode.h"
#include "core/util/ColumnLabel.h"
#include "core/value/ValueFormatter.h"

#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QSlider>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>

namespace ousia::ui {

namespace {

// The zoom levels of the slider, in order; 100 is the seventh.
constexpr int kZoomSteps[] = {25, 33, 50, 67, 75, 90, 100, 110, 125, 150, 175, 200, 250, 300, 350, 400};
constexpr int kStepCount = static_cast<int>(std::size(kZoomSteps));

int nearestZoomStep(int percent)
{
    int best = 6;
    int bestDistance = std::abs(kZoomSteps[6] - percent);
    for (int i = 0; i < kStepCount; ++i) {
        const int distance = std::abs(kZoomSteps[i] - percent);
        if (distance < bestDistance) {
            best = i;
            bestDistance = distance;
        }
    }
    return best;
}

// A figure as the bar shows and copies it: plain, without grouping.
QString figure(double value)
{
    return QString::fromStdString(core::ValueFormatter::plainNumber(value));
}

QToolButton* flatButton(const QString& name, QWidget* parent)
{
    auto* button = new QToolButton(parent);
    button->setObjectName(name);
    button->setAutoRaise(true);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setCursor(Qt::ArrowCursor);
    return button;
}

QString objectLabel(const core::DocumentModel& model, const SelectionState& selection)
{
    if (selection.objects.empty()) {
        return {};
    }
    if (selection.objects.size() == 1) {
        const core::CanvasObject* object = model.objectById(selection.objects.front());
        return object != nullptr ? QString("已选中“%1”").arg(QString::fromStdString(object->name()))
                                 : QString("已选中 1 个对象");
    }
    return QString("已选中 %1 个对象").arg(selection.objects.size());
}

} // namespace

SummaryBar::SummaryBar(app::DocumentSession& session, QWidget* parent)
    : QStatusBar(parent)
    , session_(session)
{
    setSizeGripEnabled(false);

    selectionLabel_ = new QLabel(this);
    selectionLabel_->setObjectName("selectionLabel");
    addPermanentWidget(selectionLabel_);

    // The figures: a click copies the value (PRD section 2.1.6).
    const auto addFigure = [&](const char* name, const QString& title) {
        QToolButton* button = flatButton(QString::fromLatin1(name), this);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(title + "（点击拷贝）");
        addPermanentWidget(button);
        return button;
    };
    countButton_ = addFigure("countFigure", "计数");
    sumButton_ = addFigure("sumFigure", "求和");
    averageButton_ = addFigure("averageFigure", "平均值");
    minimumButton_ = addFigure("minimumFigure", "最小值");
    maximumButton_ = addFigure("maximumFigure", "最大值");
    for (QToolButton* button : {countButton_, sumButton_, averageButton_, minimumButton_, maximumButton_}) {
        connect(button, &QToolButton::clicked, this, [this, button] {
            const QString value = button->property("value").toString();
            if (value.isEmpty()) {
                return;
            }
            QApplication::clipboard()->setText(value);
            emit valueCopied(value);
            showMessage("已拷贝 " + value, 1500);
        });
    }

    pendingLabel_ = new QLabel("  计算中…  ", this);
    pendingLabel_->setObjectName("pendingMark");
    addPermanentWidget(pendingLabel_);
    pendingLabel_->hide();

    zoomSlider_ = new QSlider(Qt::Horizontal, this);
    zoomSlider_->setObjectName("zoomSlider");
    zoomSlider_->setRange(0, kStepCount - 1);
    zoomSlider_->setValue(nearestZoomStep(100));
    zoomSlider_->setPageStep(1);
    zoomSlider_->setFixedWidth(136);
    zoomSlider_->setCursor(Qt::PointingHandCursor);
    zoomSlider_->setToolTip("缩放（Ctrl++ / Ctrl+-）");
    addPermanentWidget(zoomSlider_);
    zoomLabel_ = flatButton("zoomLabel", this);
    zoomLabel_->setText("100%");
    zoomLabel_->setToolTip("恢复到 100%");
    addPermanentWidget(zoomLabel_);

    connect(zoomSlider_, &QSlider::valueChanged, this, [this](int index) {
        if (!updating_ && index >= 0 && index < kStepCount) {
            emit zoomChangeRequested(kZoomSteps[index]);
        }
    });
    connect(zoomLabel_, &QToolButton::clicked, this, [this] { emit zoomChangeRequested(100); });

    refresh();
}

SummaryBar::~SummaryBar() = default;

SummaryBar::Summary SummaryBar::summarize(const core::DocumentModel& model, core::EntityId tableId, const CellRange& range)
{
    Summary summary;
    const core::Grid* grid = model.gridById(tableId);
    if (grid == nullptr) {
        return summary;
    }
    for (int row = range.row1; row <= range.row2 && row < grid->rowCount(); ++row) {
        if (grid->isRowHidden(row)) {
            continue;
        }
        for (int col = range.col1; col <= range.col2 && col < grid->colCount(); ++col) {
            if (grid->isColHidden(col)) {
                continue;
            }
            const core::CellValue& value = grid->valueAt(row, col);
            if (value.isEmpty()) {
                continue;
            }
            ++summary.count;
            if (value.isError()) {
                // The first error stands for all of them.
                if (summary.errorLabel.empty()) {
                    summary.errorLabel = std::string(core::errorLabel(value.errorCode()));
                }
                continue;
            }
            // Booleans are no figures; numbers, dates and durations are.
            if (value.type() == core::CellValueType::Boolean) {
                continue;
            }
            const std::optional<double> number = value.numeric();
            if (!number.has_value()) {
                continue;
            }
            summary.sum += *number;
            if (!summary.hasNumbers) {
                summary.hasNumbers = true;
                summary.minimum = *number;
                summary.maximum = *number;
            } else {
                summary.minimum = std::min(summary.minimum, *number);
                summary.maximum = std::max(summary.maximum, *number);
            }
            ++summary.numbers;
        }
    }
    summary.average = summary.numbers > 0 ? summary.sum / summary.numbers : 0.0;
    return summary;
}

QString SummaryBar::rangeText(const CellRange& range, int rowCount, int colCount)
{
    if (rowCount <= 0 || colCount <= 0) {
        return {};
    }
    const bool allRows = range.row1 <= 0 && range.row2 >= rowCount - 1;
    const bool allColumns = range.col1 <= 0 && range.col2 >= colCount - 1;
    if (allRows && allColumns) {
        return "全部单元格";
    }
    const QString first = QString::fromStdString(core::columnLabel(range.col1));
    const QString last = QString::fromStdString(core::columnLabel(range.col2));
    if (allRows) {
        return first == last ? first : first + ":" + last;
    }
    // A row's number is its position: the header row is 0.
    const QString top = QString::number(range.row1);
    const QString bottom = QString::number(range.row2);
    if (allColumns) {
        return top == bottom ? top : top + ":" + bottom;
    }
    QString text = first + top;
    if (!range.isSingleCell()) {
        text += ":" + last + bottom;
    }
    return text;
}

QString SummaryBar::selectionText() const
{
    return selectionLabel_->text();
}

void SummaryBar::setSelection(const SelectionState& selection)
{
    selection_ = selection;
    refresh();
}

void SummaryBar::documentChanged(const std::vector<core::DocumentChangeEvent>& events)
{
    for (const core::DocumentChangeEvent& event : events) {
        if (event.kind == core::DocumentChangeEvent::Kind::DocumentReloaded
            || (event.objectId != core::kInvalidId && event.objectId == selection_.activeTable)) {
            refresh();
            return;
        }
    }
}

void SummaryBar::setZoomPercent(int percent)
{
    zoom_ = percent;
    updating_ = true;
    zoomSlider_->setValue(nearestZoomStep(percent));
    updating_ = false;
    zoomLabel_->setText(QString("%1%").arg(percent));
}

void SummaryBar::setRecalculating(bool pending)
{
    pendingLabel_->setVisible(pending);
}

void SummaryBar::refresh()
{
    const core::DocumentModel& model = session_.model();

    const auto setButton = [](QToolButton* button, const QString& text, const QString& value) {
        button->setVisible(!text.isEmpty());
        button->setText(text);
        button->setProperty("value", value);
    };

    // The figures, for a selection of at least two cells (PRD section 2.1.6).
    const auto setFigures = [&](bool withFigures, const Summary& summary) {
        // The figures belong to a selection of two cells or more (PRD section 2.1).
        setButton(countButton_, withFigures ? "计数: " + QString::number(summary.count) : QString(), QString::number(summary.count));
        const bool numbers = withFigures && summary.hasNumbers;
        setButton(sumButton_, numbers ? "求和: " + figure(summary.sum) : QString(), numbers ? figure(summary.sum) : QString());
        setButton(averageButton_, numbers ? "平均: " + figure(summary.average) : QString(), numbers ? figure(summary.average) : QString());
        setButton(minimumButton_, numbers ? "最小: " + figure(summary.minimum) : QString(), numbers ? figure(summary.minimum) : QString());
        setButton(maximumButton_, numbers ? "最大: " + figure(summary.maximum) : QString(), numbers ? figure(summary.maximum) : QString());
        if (withFigures && !summary.errorLabel.empty()) {
            // An error among the cells: say which instead of adding up.
            const QString label = QString::fromStdString(summary.errorLabel);
            setButton(averageButton_, QString(), QString());
            setButton(minimumButton_, QString(), QString());
            setButton(maximumButton_, QString(), QString());
            setButton(sumButton_, "包含错误 " + label, label);
        }
    };

    const Summary none;
    if (selection_.isCellSelection()) {
        const core::Grid* grid = model.gridById(selection_.activeTable);
        const CellRange range = selection_.cells->normalized();
        selectionLabel_->setText(grid != nullptr ? QString::fromUtf8("选区: ") + rangeText(range, grid->rowCount(), grid->colCount())
                                         : QString());
        setFigures(!range.isSingleCell(), grid != nullptr ? summarize(model, selection_.activeTable, range) : none);
    } else {
        selectionLabel_->setText(objectLabel(model, selection_));
        setFigures(false, none);
    }
}

} // namespace ousia::ui
