/*
 * table-utils.h —— 文件信息表格的共用显示规则
 *
 * 所有列出文件信息的表格统一：列宽按内容决定（尽量完整展示）、
 * 单元格与表头居中、大小列按 B/KB/MB/GB/TB 自动选单位。
 */
#ifndef RH_GUI_TABLE_UTILS_H
#define RH_GUI_TABLE_UTILS_H

#include <QGuiApplication>
#include <QHeaderView>
#include <QScreen>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QWidget>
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

/* 若内容总宽超过当前对话框宽度，就把对话框撑宽到内容宽（不超过屏幕），
 * 让信息尽量完整展示；超过屏幕时由表格横向滚动条兜底。 */
inline void fitDialogWidth(QWidget *dialog, QTableWidget *table, int minWidth)
{
    if (dialog == nullptr || table == nullptr)
        return;
    int total = table->frameWidth() * 2 + 4;
    for (int c = 0; c < table->columnCount(); c++)
        total += table->columnWidth(c) + 6;
    QScreen *screen = QGuiApplication::primaryScreen();
    const int available = screen != nullptr
        ? screen->availableGeometry().width() - 80 : 1600;
    const int target = qBound(qMax(minWidth, dialog->width()), total + 40,
                              qMax(minWidth, available));
    if (target > dialog->width())
        dialog->resize(target, dialog->height());
}

} // namespace rh_ui

#endif /* RH_GUI_TABLE_UTILS_H */
