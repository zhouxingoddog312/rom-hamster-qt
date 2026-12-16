#pragma once

#include <QDialog>
#include <QSize>
#include <QStringList>

class QCheckBox;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;

/*
 * 导入前的确认框。不用 QMessageBox 的原因：它的「Yes/No」与「Show Details…」
 * 文案来自 qtbase 自带翻译文件，只装 Qt 运行库时始终是英文，与界面其它中文
 * 内容不一致；这里自绘按钮与详情区，文案统一走本应用的翻译。
 *
 * 目标目录已有同名文件时，处理方式也在这里选（覆盖 / 改名共存 / 跳过），
 * 不再单独弹一个对话框。
 */
class ImportConfirmDialog : public QDialog
{
    Q_OBJECT

public:
    ImportConfirmDialog(const QString &title, const QString &text,
                        const QString &details, bool withDatOption,
                        bool confirm,
                        const QStringList &collisions = QStringList(),
                        QWidget *parent = nullptr);

    /* 仅在 withDatOption 为 true 时有意义 */
    bool datNamesChecked() const;

    /* 仅在构造时传入非空 collisions 时有意义；返回 RhImportCollisionAction
     * 的整数值，避免 GUI 头文件依赖核心枚举。 */
    int collisionAction() const;

private:
    void toggleDetails();
    void addCollisionGroup(const QStringList &collisions);
    /* 布局完成后（0ms 定时器）按文档真实渲染高度贴合详情框。 */
    void fitDetailHeight();

    QCheckBox *m_datNames = nullptr;
    QWidget *m_detailBox = nullptr;
    QPlainTextEdit *m_detailView = nullptr;
    QPushButton *m_detailButton = nullptr;
    QRadioButton *m_collisionOverwrite = nullptr;
    QRadioButton *m_collisionCoexist = nullptr;
    QRadioButton *m_collisionSkip = nullptr;
    bool m_expanded = false;
    QSize m_collapsedSize;
    int m_fixedWidth = 0;
};
