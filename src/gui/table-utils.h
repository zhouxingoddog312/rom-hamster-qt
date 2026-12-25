/*
 * table-utils.h —— 文件信息表格的共用显示规则
 *
 * 所有列出文件信息的表格统一：列宽按内容决定但设上限、列宽总和填满可视区、
 * 单元格与表头居中、大小列按 B/KB/MB/GB/TB 自动选单位。对话框自身宽度不随
 * 内容变化，超长内容交给列内省略与横向滚动条。
 */
#ifndef RH_GUI_TABLE_UTILS_H
#define RH_GUI_TABLE_UTILS_H

#include <QAbstractItemView>
#include <QEvent>
#include <QFontMetrics>
#include <QHeaderView>
#include <QList>
#include <QMouseEvent>
#include <QObject>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QtGlobal>

namespace rh_ui {

inline QString formatSize(qint64 bytes)
{
    if (bytes < 0)
        return QString();
    if (bytes == 0)
        return QStringLiteral("0 B");
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        unit++;
    }
    return QStringLiteral("%1 %2")
        .arg(value, 0, 'f', unit == 0 ? 0 : 1)
        .arg(QString::fromLatin1(units[unit]));
}

/* 列宽状态：基准列宽（按内容算出的上限内宽度）与上次写入的列宽。二者
 * 不同说明列宽被外部改过（用户拖动或代码另行设置），要把当前值当新基准。 */
inline QList<int> tableWidths(QTableWidget *table)
{
    QList<int> widths;
    for (int c = 0; c < table->columnCount(); c++)
        widths.append(table->columnWidth(c));
    return widths;
}

inline QVariantList toVariantList(const QList<int> &widths)
{
    QVariantList list;
    for (int w : widths)
        list.append(w);
    return list;
}

/*
 * 把列宽总和补齐到可视区宽度：多出来的空白按基准列宽比例分摊，余数给最宽
 * 的列。窗口变窄时回到基准列宽（出现横向滚动条），不会越撑越大。
 */
inline void fillTableWidth(QTableWidget *table)
{
    if (table == nullptr || table->columnCount() <= 0)
        return;
    /* 最后一列自动拉伸的表格本来就填满，不必再分摊。 */
    if (table->horizontalHeader()->stretchLastSection())
        return;

    const int columns = table->columnCount();
    const QList<int> current = tableWidths(table);
    const QVariantList appliedVar = table->property("rhAppliedWidths").toList();

    QList<int> base;
    bool reuseBase = appliedVar.size() == columns;
    for (int c = 0; reuseBase && c < columns; c++)
        reuseBase = appliedVar.at(c).toInt() == current.at(c);
    if (reuseBase) {
        const QVariantList baseVar = table->property("rhBaseWidths").toList();
        if (baseVar.size() == columns) {
            for (int c = 0; c < columns; c++)
                base.append(baseVar.at(c).toInt());
        } else {
            reuseBase = false;
        }
    }
    if (!reuseBase)
        base = current;

    int total = 0;
    for (int w : base)
        total += w;
    if (total <= 0)
        return;

    const int available = table->viewport()->width();
    QList<int> target;
    if (available <= total) {
        target = base;
    } else {
        const int extra = available - total;
        int widest = 0;
        for (int c = 1; c < columns; c++) {
            if (base.at(c) > base.at(widest))
                widest = c;
        }
        int assigned = 0;
        for (int c = 0; c < columns; c++) {
            if (c == widest) {
                target.append(0);
                continue;
            }
            const int share =
                static_cast<int>(static_cast<qint64>(extra) * base.at(c) / total);
            target.append(base.at(c) + share);
            assigned += share;
        }
        target[widest] = base.at(widest) + (extra - assigned);
    }

    for (int c = 0; c < columns; c++) {
        if (table->columnWidth(c) != target.at(c))
            table->setColumnWidth(c, target.at(c));
    }
    table->setProperty("rhBaseWidths", toVariantList(base));
    table->setProperty("rhAppliedWidths", toVariantList(target));
}

/* 监听可视区尺寸变化，窗口放大后重新分摊（不需要 Q_OBJECT：只重写虚函数）。 */
class TableWidthFiller : public QObject {
public:
    explicit TableWidthFiller(QTableWidget *table) : QObject(table), m_table(table) {}

    void schedule()
    {
        QTimer::singleShot(0, this, [this]() { fillTableWidth(m_table); });
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_table->viewport() && event->type() == QEvent::Resize)
            fillTableWidth(m_table);
        return QObject::eventFilter(watched, event);
    }

private:
    QTableWidget *m_table;
};

inline void centerTableItems(QTableWidget *table)
{
    if (table == nullptr)
        return;
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignCenter);
    for (int r = 0; r < table->rowCount(); r++) {
        for (int c = 0; c < table->columnCount(); c++) {
            QTableWidgetItem *item = table->item(r, c);
            if (item != nullptr)
                item->setTextAlignment(Qt::AlignCenter);
        }
    }
    for (int c = 0; c < table->columnCount(); c++) {
        QTableWidgetItem *header = table->horizontalHeaderItem(c);
        if (header != nullptr)
            header->setTextAlignment(Qt::AlignCenter);
    }
}

/*
 * 统一表格外观：按内容定列宽，但每列不超过 maxColumnWidth（默认 360px），
 * 超出部分由省略号 + 悬停提示/横向滚动条处理；列宽合计不足可视区时按比例
 * 分摊补满右侧；表头与内容居中。不改变对话框尺寸。
 */
inline void applyTableLayout(QTableWidget *table, int maxColumnWidth = 360)
{
    if (table == nullptr)
        return;
    centerTableItems(table);
    table->resizeColumnsToContents();
    for (int c = 0; c < table->columnCount(); c++) {
        if (table->columnWidth(c) > maxColumnWidth)
            table->setColumnWidth(c, maxColumnWidth);
    }
    table->setProperty("rhBaseWidths", toVariantList(tableWidths(table)));
    table->setProperty("rhAppliedWidths", QVariant());

    auto *filler = static_cast<TableWidthFiller *>(
        table->property("rhWidthFiller").value<void *>());
    if (filler == nullptr) {
        filler = new TableWidthFiller(table);
        table->viewport()->installEventFilter(filler);
        table->setProperty("rhWidthFiller",
                           QVariant::fromValue(static_cast<void *>(filler)));
    }
    filler->schedule();
}

/* 点击表格空白处取消选择：没有命中任何单元格时清空选中与当前行，让
 * “补入”等按未选中行工作的按钮回到可用状态。 */
class BlankClickClearer : public QObject {
public:
    explicit BlankClickClearer(QTableWidget *table) : QObject(table), m_table(table) {}

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_table->viewport() && event->type() == QEvent::MouseButtonPress) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton
                && !m_table->indexAt(mouse->position().toPoint()).isValid()) {
                /* 先清当前行再清选中：clearSelection() 不会改当前行，若顺序反了，
                 * 补入/替换的状态更新读到的还是旧行名字，按钮会保持禁用。 */
                m_table->setCurrentCell(-1, -1);
                m_table->clearSelection();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QTableWidget *m_table;
};

inline void enableBlankClickClear(QTableWidget *table)
{
    if (table == nullptr
        || table->property("rhBlankClickClear").toBool())
        return;
    auto *clearer = new BlankClickClearer(table);
    table->viewport()->installEventFilter(clearer);
    table->setProperty("rhBlankClickClear", true);
}

} // namespace rh_ui

#endif /* RH_GUI_TABLE_UTILS_H */
