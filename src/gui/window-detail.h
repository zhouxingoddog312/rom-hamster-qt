/*
 * window-detail.h —— 游戏详情（ARCHITECTURE.md §11）
 *
 * 元数据 + 8 类资源分页：ROM 文件 / 封面 / 截图 / 视频 / 横幅 / 合成图 /
 * 说明 / 补丁。图片在工作线程解码并写磁盘缩略图缓存；视频默认外部播放器。
 * 每个文件带完整性状态；缺失可点击补入，已入库文件支持替换/重命名/删除。
 */
#ifndef RH_GUI_WINDOW_DETAIL_H
#define RH_GUI_WINDOW_DETAIL_H

#include <QDialog>
#include <QString>

#include "core-bridge.h"

class QLabel;
class QTabWidget;
class QVBoxLayout;

class DetailWindow : public QDialog {
    Q_OBJECT
public:
    DetailWindow(RhStore *store, const QString &root, const QString &gameId,
                 QWidget *parent = nullptr);
    ~DetailWindow() override;

private:
    void     buildContent();
    void     rebuild();
    QWidget *buildRomTab();
    QWidget *buildMediaTab(const QString &kind, bool externalPlayer);
    QWidget *buildDescriptionTab();
    QString  filePath(const QString &filename) const;
    /* 0=正常 1=缺失 2=大小不符 */
    int      fileStatus(const QString &filename, qint64 expectedSize) const;
    void     installFile(const QString &kind, const QString &filename, bool replace);
    void     renameFile(const QString &kind, const QString &filename);
    /* A：文件移入回收库，保留记录（状态变缺失，可还原/补入） */
    void     parkFile(const QString &kind, const QString &filename);
    /* B：删除该条记录（及文件），行消失；缺失条目也可用 */
    void     removeFile(const QString &kind, const QString &filename);

    RhStore      *m_store = nullptr;
    RhGameDetail *m_detail = nullptr;
    QString       m_root;
    QString       m_gameId;
    QString       m_dirPath;
    QString       m_loadError;
    QVBoxLayout  *m_layout = nullptr;
    QTabWidget   *m_tabs = nullptr;
};

#endif /* RH_GUI_WINDOW_DETAIL_H */
