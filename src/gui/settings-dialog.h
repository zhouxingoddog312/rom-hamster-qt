#ifndef RH_GUI_SETTINGS_DIALOG_H
#define RH_GUI_SETTINGS_DIALOG_H

#include <QDialog>
#include <QString>

class QLineEdit;

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(const QString &dbPath, const QString &root,
                   QWidget *parent = nullptr);

private:
    void browseRoot();
    void openDirectory(const QString &path);
    void save();

    QString m_dbPath;
    QString m_root;
    QLineEdit *m_rootEdit = nullptr;
};

#endif /* RH_GUI_SETTINGS_DIALOG_H */
