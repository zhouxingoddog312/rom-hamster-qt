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

#ifdef RH_MULTIMEDIA
class QMediaPlayer;
class QPushButton;
class QStackedWidget;
class QVideoWidget;
#endif

class DetailWindow : public QDialog {
    Q_OBJECT
public:
    /* rules 用于「补入/替换」按平台后缀过滤，可为 NULL（此时只给所有文件）。 */
    DetailWindow(RhStore *store, const RhPlatformRules *rules, const QString &root,
                 const QString &gameId, QWidget *parent = nullptr);
    ~DetailWindow() override;

protected:
    bool event(QEvent *event) override;

private:
    void     buildContent();
    void     rebuild();
    /* 当前页面展示内容 + 磁盘文件状态的指纹：重新激活窗口时发现外部
     * 变化（回收库还原、CLI、其他程序改文件）才重建，否则保持现状。 */
    QString  stateSignature() const;
    QWidget *buildRomTab();
    QWidget *buildMediaTab(const QString &kind, bool externalPlayer);
    QWidget *buildDescriptionTab();
    QString  filePath(const QString &filename) const;
    /* 0=正常 1=缺失 2=大小不符 */
    int      fileStatus(const QString &filename, qint64 expectedSize) const;
    void     installFile(const QString &kind, const QString &filename, bool replace);
    /* 该分页该类型原本没有这个文件时追加一条记录（未选中任何行点“补入”） */
    void     addFile(const QString &kind);
    void     renameFile(const QString &kind, const QString &filename);
    /* A：文件移入回收库，保留记录（状态变缺失，可还原/补入） */
    void     parkFile(const QString &kind, const QString &filename);
    /* B：删除该条记录（及文件），行消失；缺失条目也可用 */
    void     removeFile(const QString &kind, const QString &filename);
#ifdef RH_MULTIMEDIA
    /* 移动/改名/替换磁盘文件前先停播并断开源：播放器占着文件句柄时
     * Windows 会拒绝移动，表现为“错误：i/o error”。 */
    void     releaseVideoSource();
#endif

    RhStore      *m_store = nullptr;
    /* 只读引用，由主窗口持有并保证生命周期长于详情页。 */
    const RhPlatformRules *m_rules = nullptr;
    RhGameDetail *m_detail = nullptr;
    QString       m_root;
    QString       m_gameId;
    QString       m_dirPath;
    QString       m_loadError;
    QVBoxLayout  *m_layout = nullptr;
    QTabWidget   *m_tabs = nullptr;
    QString       m_signature;

#ifdef RH_MULTIMEDIA
    /* 视频分页的内嵌播放器；随分页一起销毁，rebuild() 时先清空指针。 */
    QMediaPlayer   *m_videoPlayer = nullptr;
    QStackedWidget *m_videoStack = nullptr;
    QVideoWidget   *m_videoOut = nullptr;
    QWidget        *m_videoTransport = nullptr;
#endif
};

#endif /* RH_GUI_WINDOW_DETAIL_H */
