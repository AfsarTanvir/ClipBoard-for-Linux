#include "HistoryFilterModel.h"

#include "HistoryModel.h"

void HistoryFilterModel::setFilter(Filter filter)
{
    if (filter == m_filter)
        return;
    // begin/endFilterChange replace invalidateRowsFilter() from Qt 6.10 on.
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_filter = filter;
    endFilterChange(Direction::Rows);
#else
    m_filter = filter;
    invalidateRowsFilter();
#endif
}

bool HistoryFilterModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    const QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
    switch (m_filter) {
    case Filter::All:
        return true;
    case Filter::Text:
        return !index.data(HistoryModel::IsImageRole).toBool();
    case Filter::Images:
        return index.data(HistoryModel::IsImageRole).toBool();
    case Filter::Pinned:
        return index.data(HistoryModel::PinnedRole).toBool();
    }
    return true;
}
