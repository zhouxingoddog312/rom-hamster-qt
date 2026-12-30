#include "settings-dialog.h"
#include "dialog-buttons.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

#include "config-paths.h"

SettingsDialog::SettingsDialog(const QString &dbPath, const QString &root,
                               QWidget *parent)
    : QDialog(parent), m_dbPath(dbPath)
{
    setWindowTitle(tr("Program Settings"));
    resize(680, 0);

    /* 展示层统一用当前系统的原生分隔符；内部路径仍保持 '/'，不写回配置。 */
    m_rootEdit = new QLineEdit(QDir::toNativeSeparators(root), this);
    m_rootEdit->setReadOnly(true);
    auto *switchButton = new QPushButton(tr("Switch Library Directory"), this);
    auto *rootRow = new QHBoxLayout();
    rootRow->addWidget(m_rootEdit, 1);
    rootRow->addWidget(switchButton);

    auto *dbEdit = new QLineEdit(QDir::toNativeSeparators(m_dbPath), this);
    dbEdit->setReadOnly(true);
    dbEdit->setPlaceholderText(tr("In-memory database"));

    auto *configEdit = new QLineEdit(QDir::toNativeSeparators(guiConfigDir()), this);
    configEdit->setReadOnly(true);
    auto *openConfig = new QPushButton(tr("Open"), this);
    auto *configRow = new QHBoxLayout();
    configRow->addWidget(configEdit, 1);
    configRow->addWidget(openConfig);

    auto *dataEdit = new QLineEdit(QDir::toNativeSeparators(guiDataDir()), this);
    dataEdit->setReadOnly(true);
    auto *openData = new QPushButton(tr("Open"), this);
    auto *dataRow = new QHBoxLayout();
    dataRow->addWidget(dataEdit, 1);
    dataRow->addWidget(openData);

    auto *form = new QFormLayout();
    form->addRow(tr("Library root:"), rootRow);
    form->addRow(tr("Database file:"), dbEdit);
    form->addRow(tr("Configuration directory:"), configRow);
    form->addRow(tr("Data directory:"), dataRow);

    auto *note = new QLabel(
        tr("Use Switch Library Directory above to create or switch libraries; it "
           "takes effect immediately. This dialog only shows the current paths. "
           "Platform rules, DAT sources, and front-end specs are edited from the "
           "Settings menu."),
        this);
    note->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    rh_ui::localizeStandardButtons(buttons);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(buttons);

    connect(switchButton, &QPushButton::clicked, this, &SettingsDialog::requestSwitch);
    connect(openConfig, &QPushButton::clicked, this,
            [this]() { openDirectory(guiConfigDir()); });
    connect(openData, &QPushButton::clicked, this,
            [this]() { openDirectory(guiDataDir()); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void SettingsDialog::requestSwitch()
{
    m_switchRequested = true;
    accept();
}

void SettingsDialog::openDirectory(const QString &path)
{
    if (path.isEmpty())
        return;
    if (!QDir().mkpath(path)) {
        QMessageBox::warning(this, tr("Open Directory"),
                             tr("Cannot create the directory: %1")
                                 .arg(QDir::toNativeSeparators(path)));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}
