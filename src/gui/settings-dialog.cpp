#include "settings-dialog.h"
#include "dialog-buttons.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QUrl>
#include <QVBoxLayout>

#include "config-paths.h"

SettingsDialog::SettingsDialog(const QString &dbPath, const QString &root, QWidget *parent)
    : QDialog(parent), m_dbPath(dbPath), m_root(root)
{
    setWindowTitle(tr("Program Settings"));
    resize(680, 0);

    m_rootEdit = new QLineEdit(m_root, this);
    auto *browseButton = new QPushButton(tr("Browse…"), this);
    auto *rootRow = new QHBoxLayout();
    rootRow->addWidget(m_rootEdit, 1);
    rootRow->addWidget(browseButton);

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
        tr("Changing the library root takes effect after restarting the program. "
           "Platform rules, DAT sources, and front-end specs are edited from the Settings menu."),
        this);
    note->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    rh_ui::localizeStandardButtons(buttons);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(buttons);

    connect(browseButton, &QPushButton::clicked, this, &SettingsDialog::browseRoot);
    connect(openConfig, &QPushButton::clicked, this,
            [this]() { openDirectory(guiConfigDir()); });
    connect(openData, &QPushButton::clicked, this,
            [this]() { openDirectory(guiDataDir()); });
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void SettingsDialog::browseRoot()
{
    const QString start = m_rootEdit->text().isEmpty()
        ? QDir::homePath()
        : m_rootEdit->text();
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Select ROM Library Root Directory"), start);
    if (!dir.isEmpty())
        m_rootEdit->setText(QDir::toNativeSeparators(dir));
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

void SettingsDialog::save()
{
    const QString root = QDir::fromNativeSeparators(m_rootEdit->text().trimmed());
    if (root.isEmpty()) {
        QMessageBox::warning(this, tr("Program Settings"),
                             tr("The library root cannot be empty."));
        return;
    }
    if (!QFileInfo(root).isDir() && !QDir().mkpath(root)) {
        QMessageBox::warning(this, tr("Program Settings"),
                             tr("Cannot create the library root: %1")
                                 .arg(QDir::toNativeSeparators(root)));
        return;
    }

    if (root != m_root) {
        QSettings settings;
        settings.setValue(QStringLiteral("library/root"), root);
        settings.sync();
        QMessageBox::information(
            this, tr("Program Settings"),
            tr("The library root has been updated. Restart the program to open the new library."));
    }
    accept();
}
