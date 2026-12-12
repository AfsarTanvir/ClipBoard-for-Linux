#pragma once

#include <QSortFilterProxyModel>

// The popup's view of the history: all items, or only text, images or pinned
// items. Row numbers here are the ones the popup shows (and 1-9 paste);
// Ctrl+Alt+1..9 always use the full list in HistoryModel.
class HistoryFilterModel : public QSortFilterProxyModel
{
    Q_OBJECT

public:
    enum class Filter { All, Text, Images, Pinned };

    using QSortFilterProxyModel::QSortFilterProxyModel;

    Filter filter() const { return m_filter; }
    void setFilter(Filter filter);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;

private:
    Filter m_filter = Filter::All;
};
