#pragma once

#include "core/model/Document.h"
#include "ui/Selection.h"

#include <QStatusBar>

#include <vector>

class QLabel;
class QSlider;
class QToolButton;

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// The status bar (PRD section 2.1.6): what is selected and — for two or more
// cells — count, sum, average, minimum and maximum, each a button that copies
// its value; on the right the zoom slider and a mark while formulas are still
// being computed. Messages take the space in between.
class SummaryBar : public QStatusBar {
    Q_OBJECT

public:
    explicit SummaryBar(app::DocumentSession& session, QWidget* parent = nullptr);
    ~SummaryBar() override;

    // Statistics of the cells of a range: numbers (also dates and durations)
    // go into the figures, text and blanks only into the count.
    struct Summary {
        int count = 0;   // cells that hold anything
        int numbers = 0; // cells that hold a number
        double sum = 0.0;
        double average = 0.0;
        double minimum = 0.0;
        double maximum = 0.0;
        bool hasNumbers = false;
        // An error is among the cells: the figures give way to its label.
        std::string errorLabel;
    };
    static Summary summarize(const core::DocumentModel& model, core::EntityId tableId, const CellRange& range);

    // "B3", "B2:C5", "B:C", "3:5" — what the selection names.
    static QString rangeText(const CellRange& range, int rowCount, int colCount);
    // The bar's one line about the selection: "选区: B2:B5".
    QString selectionText() const;

public slots:
    void setSelection(const SelectionState& selection);
    // The model changed: the figures are computed again.
    void documentChanged(const std::vector<core::DocumentChangeEvent>& events);
    void setZoomPercent(int percent);
    void setRecalculating(bool pending);

signals:
    void zoomChangeRequested(int percent);
    void valueCopied(const QString& text);

private:
    void refresh();

    app::DocumentSession& session_;
    SelectionState selection_;
    int zoom_ = 100;
    bool updating_ = false;
    QLabel* selectionLabel_ = nullptr;
    QToolButton* countButton_ = nullptr;
    QToolButton* sumButton_ = nullptr;
    QToolButton* averageButton_ = nullptr;
    QToolButton* minimumButton_ = nullptr;
    QToolButton* maximumButton_ = nullptr;
    QLabel* pendingLabel_ = nullptr;
    QSlider* zoomSlider_ = nullptr;
    QToolButton* zoomLabel_ = nullptr;
};

} // namespace ousia::ui
