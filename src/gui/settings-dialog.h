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

    /* 用户点了「切换库目录」：由调用方选目录并立即切换/新建库。 */
    bool switchRequested() const { return m_switchRequested; }

private:
    void requestSwitch();
    void openDirectory(const QString &path);

    QString m_dbPath;
    QLineEdit *m_rootEdit = nullptr;
    bool m_switchRequested = false;
};

#endif /* RH_GUI_SETTINGS_DIALOG_H */
