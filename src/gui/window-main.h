/*
 * window-main.h —— 主窗口（ARCHITECTURE.md §11）
 *
 * QTableView + 筛选栏；筛选交给核心 query，按视口分页取数。
 * 拖拽与菜单都走同一条两阶段导入管线。
 */
#ifndef RH_GUI_WINDOW_MAIN_H
#define RH_GUI_WINDOW_MAIN_H

#include <QMainWindow>
#include <QList>
#include <QString>
#include <QStringList>

#include "core-bridge.h"

class GameTableModel;
class DatDialog;
class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QTableView;
class QTimer;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(RhStore *store, const QString &dbPath, const QString &root,
               RhPlatformRules *rules, QWidget *parent = nullptr);

    /* 绑定（或切换）库；store 为 nullptr 表示尚未打开库。 */
    void openLibrary(RhStore *store, const QString &dbPath, const QString &root,
                     RhPlatformRules *rules);

    /* 供单实例转发的参数使用：目录直接进入导入流程 */
    void openImportDirectories(const QStringList &paths);
    void activateFromSecondInstance(const QStringList &arguments);

signals:
    /* 程序设置里的“切换库目录”；由 main 负责选目录并调用 openLibrary */
    void openLibraryRequested();

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void buildActions();
    void buildToolBar();
    void applyStoreState();
    void setLibraryActionsEnabled(bool enabled);
    void refreshPlatforms();
    void updateStatus();
    void openCurrentDetail();
    void deleteCurrentGame();
    void chooseAndImport();
    void chooseAndImportFiles();
    void startImport(const QStringList &directories);
    /* 导入目录/文件选择器的起始目录与“记住上次来源”。 */
    QString importStartDir() const;
    void rememberImportSource(const QString &path);

    RhStore        *m_store;
    QString         m_dbPath;
    QString         m_root;
    RhPlatformRules *m_rules;
    /* DAT 下载窗口（非模态）：下载中可以关到后台，菜单里再打开同一个实例。 */
    DatDialog *m_datDialog = nullptr;
    bool            m_readOnly = false;
    bool            m_importing = false;

    GameTableModel *m_model = nullptr;
    QTableView     *m_table = nullptr;
    QLineEdit      *m_search = nullptr;
    QComboBox      *m_platformBox = nullptr;
    QComboBox      *m_sortBox = nullptr;
    QCheckBox      *m_descCheck = nullptr;
    QLabel         *m_statusLabel = nullptr;
    QLabel         *m_libraryLabel = nullptr;
    QTimer         *m_searchTimer = nullptr;
    QAction        *m_importAction = nullptr;
    QAction        *m_importFilesAction = nullptr;
    QAction        *m_refreshAction = nullptr;
    QAction        *m_detailAction = nullptr;
    QAction        *m_deleteAction = nullptr;
    QAction        *m_trashAction = nullptr;
    QList<QAction *> m_libraryActions;
};

#endif /* RH_GUI_WINDOW_MAIN_H */
