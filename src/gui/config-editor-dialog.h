#ifndef RH_GUI_CONFIG_EDITOR_DIALOG_H
#define RH_GUI_CONFIG_EDITOR_DIALOG_H

#include <QDialog>
#include <QString>

class QLabel;
class QPlainTextEdit;

enum class ConfigKind {
    PlatformRules,
    DatSources,
    FrontendSpec,
};

/*
 * 通用配置文件编辑器。
 *
 * targetPath 是保存位置（用户覆盖），templatePath 是“恢复默认”的内容来源。
 * 保存前会按 kind 用核心解析器校验，避免把语法错误写进生效文件。
 */
class ConfigEditorDialog : public QDialog {
    Q_OBJECT
public:
    ConfigEditorDialog(ConfigKind kind, const QString &targetPath,
                       const QString &templatePath, const QString &title,
                       QWidget *parent = nullptr);

private:
    void save();
    void restoreTemplate();
    bool validate(const QString &path, QString *error) const;
    QString readFile(const QString &path) const;

    ConfigKind m_kind;
    QString m_targetPath;
    QString m_templatePath;
    QPlainTextEdit *m_text = nullptr;
    QLabel *m_status = nullptr;
};

#endif /* RH_GUI_CONFIG_EDITOR_DIALOG_H */
