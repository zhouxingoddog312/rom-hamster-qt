/*
 * progress-dialog.h —— 更新进度时不处理事件的进度框
 *
 * QProgressDialog 在模态状态下 setValue() 会调用 processEvents()：后台线程的
 * finished 槽可能就在这次 setValue 内部被派发，把进度框 close 并 deleteLater，
 * 外层代码继续访问该对象就会在 Qt6Widgets 里访问越界（第 16 批验收：手工输入
 * 导出目录后程序无响应并退出，WER 记录 c0000005 / Qt6Widgets）。
 *
 * 这里用普通 QDialog + QProgressBar，更新只改控件、不跑嵌套事件循环，
 * 收尾信号只在正常事件循环里到达，生命周期可预期。
 */
#ifndef RH_GUI_PROGRESS_DIALOG_H
#define RH_GUI_PROGRESS_DIALOG_H

#include <QDialog>
#include <QString>

class QLabel;
class QProgressBar;
class QPushButton;

class RhProgressDialog : public QDialog {
    Q_OBJECT
public:
    RhProgressDialog(const QString &text, int maximum, QWidget *parent = nullptr);

    void setMaximum(int maximum);
    void setValue(int value);
    void setLabelText(const QString &text);
    /* 传 nullptr 隐藏取消按钮（例如已经在取消中）。 */
    void setCancelButton(QPushButton *button);
    QPushButton *cancelButton() const { return m_cancel; }

signals:
    void canceled();

private:
    QLabel *m_label = nullptr;
    QProgressBar *m_bar = nullptr;
    QPushButton *m_cancel = nullptr;
};

#endif /* RH_GUI_PROGRESS_DIALOG_H */
