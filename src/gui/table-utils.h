/*
 * table-utils.h —— 文件信息表格的共用显示规则
 *
 * 所有列出文件信息的表格统一：列宽按内容决定但设上限、单元格与表头居中、
 * 大小列按 B/KB/MB/GB/TB 自动选单位。对话框自身宽度不随内容变化，
 * 超长内容交给列内省略与横向滚动条。
 */
#ifndef RH_GUI_TABLE_UTILS_H
#define RH_GUI_TABLE_UTILS_H

#include <QAbstractItemView>
#include <QFontMetrics>
#include <QHeaderView>
#include <QTableWidget>
#include <QTableWidgetItem>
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
 * 超出部分由省略号 + 悬停提示/横向滚动条处理；表头与内容居中。
 * 不改变对话框尺寸。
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
}

} // namespace rh_ui

#endif /* RH_GUI_TABLE_UTILS_H */
