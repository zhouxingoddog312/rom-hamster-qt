/*
 * dat-dialog.h —— GUI 的 DAT 源管理（与 CLI 的 dat update 对等）
 *
 * 只负责界面与线程编排；下载、校验、索引全部复用核心的 dat-fetch / dat。
 */
#ifndef RH_GUI_DAT_DIALOG_H
#define RH_GUI_DAT_DIALOG_H

#include <atomic>

#include <QDialog>
#include <QString>
#include <QThread>
#include <QVector>

#include "core-bridge.h"

class QLabel;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QCheckBox;

/*
 * 后台下载线程：一次处理清单里的全部或指定行。
 * rows 为空表示全部；否则只处理这些行号，信号里仍用原表行号。
 * checkOnly 时只比对；否则下载并按 importAfter 决定是否建索引。
 */
class DatFetchThread : public QThread
{
    Q_OBJECT

public:
    DatFetchThread(GPtrArray *sources, const QString &dir, const QString &dbPath,
                   bool checkOnly, bool importAfter,
                   const QVector<int> &rows = QVector<int>(),
                   QObject *parent = nullptr);

    void requestCancel();
    bool isCancelled() const;

signals:
    void rowStatus(int row, const QString &text);
    void rowProgress(int row, int percent);
    void rowDone(int row);
    /* checkOnly 时 updated 表示"已是最新"的数量。 */
    void finishedSummary(int updated, int available, int failed,
                         bool cancelled, bool checkOnly);
    void failedToStart(const QString &message);

protected:
    void run() override;

private:
    GPtrArray *m_sources;
    QString m_dir;
    QString m_dbPath;
    bool m_checkOnly;
    bool m_importAfter;
    QVector<int> m_rows;
    std::atomic<bool> m_cancel{false};
};

class DatDialog : public QDialog
{
    Q_OBJECT

public:
    explicit DatDialog(const QString &dbPath, const RhPlatformRules *rules,
                       QWidget *parent = nullptr);
    ~DatDialog() override;

signals:
    /* 下载并索引完成后发出：主窗口据此刷新列表（DAT 校验列可能已变化）。 */
    void datIndexed();

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void updateSelected();
    void deleteSelected();
    /* 把用户自己放进 dats 目录、还没建索引的 DAT 索引进当前库。 */
    void indexLocalDat();
    void cancel();
    void rowStatus(int row, const QString &text);
    void rowProgress(int row, int percent);
    void rowDone(int row);
    void finishedSummary(int updated, int available, int failed,
                         bool cancelled, bool checkOnly);
    void failedToStart(const QString &message);

private:
    void populate();
    void start(bool checkOnly, bool importAfter,
               const QVector<int> &rows = QVector<int>());
    void setRunning(bool running);
    void stopThread();
    void updateSelectionState();
    QVector<int> checkedRows() const;

    QString m_dbPath;
    QString m_dir;
    /* 平台规则（platforms.conf）：索引本地 DAT 时补全可选平台。 */
    const RhPlatformRules *m_rules = nullptr;
    char *m_manifest = nullptr;
    GPtrArray *m_sources = nullptr;
    DatFetchThread *m_thread = nullptr;

    QLabel *m_manifestLabel = nullptr;
    QCheckBox *m_selectAll = nullptr;
    QTableWidget *m_table = nullptr;
    QProgressBar *m_progress = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_updateButton = nullptr;
    QPushButton *m_indexButton = nullptr;
    QPushButton *m_deleteButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QPushButton *m_closeButton = nullptr;
    bool m_updatingChecks = false;
    bool m_indexed = false;
};

#endif /* RH_GUI_DAT_DIALOG_H */
