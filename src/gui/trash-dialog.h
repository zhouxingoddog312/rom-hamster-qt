/*
 * trash-dialog.h —— 库内回收库（ARCHITECTURE.md §3.6、§11）
 *
 * 列出被删除的游戏/文件，支持还原、彻底删除和清空。文件实际存放在
 * <库根>/.trash/<id>/，记录快照在 trash_* 表。
 */
#ifndef RH_GUI_TRASH_DIALOG_H
#define RH_GUI_TRASH_DIALOG_H

#include <QDialog>
#include <QString>

#include "core-bridge.h"

class QPushButton;
class QTableWidget;

class TrashDialog : public QDialog {
    Q_OBJECT
public:
    TrashDialog(RhStore *store, const QString &root, QWidget *parent = nullptr);

private:
    void reload();
    void updateButtons();
    QString selectedId() const;
    void restoreSelected();
    void purgeSelected();
    void clearAll();

    RhStore     *m_store = nullptr;
    QString      m_root;
    QTableWidget *m_table = nullptr;
    /* 列宽只在首次有数据时按内容确定；之后还原/删除导致行变化时不再
     * 自动收缩，用户手动调过的宽度也保持不变。 */
    bool          m_columnsSized = false;
    QPushButton *m_restore = nullptr;
    QPushButton *m_purge = nullptr;
    QPushButton *m_clear = nullptr;
};

#endif /* RH_GUI_TRASH_DIALOG_H */
