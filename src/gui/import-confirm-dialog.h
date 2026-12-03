#pragma once

#include <QDialog>

class QCheckBox;
class QPlainTextEdit;
class QPushButton;

/*
 * 导入前的确认框。不用 QMessageBox 的原因：它的「Yes/No」与「Show Details…」
 * 文案来自 qtbase 自带翻译文件，只装 Qt 运行库时始终是英文，与界面其它中文
 * 内容不一致；这里自绘按钮与详情区，文案统一走本应用的翻译。
 */
class ImportConfirmDialog : public QDialog
{
    Q_OBJECT

public:
    ImportConfirmDialog(const QString &title, const QString &text,
                        const QString &details, bool withDatOption,
                        QWidget *parent = nullptr);

    /* 仅在 withDatOption 为 true 时有意义 */
    bool datNamesChecked() const;

private:
    void toggleDetails();

    QCheckBox *m_datNames = nullptr;
    QWidget *m_detailBox = nullptr;
    QPushButton *m_detailButton = nullptr;
};
