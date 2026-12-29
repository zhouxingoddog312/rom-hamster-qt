#include "config-editor-dialog.h"
#include "dialog-buttons.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QVBoxLayout>

#include "core-bridge.h"

namespace {

QString errorText(const gchar *message, RhErr err)
{
    if (message != nullptr && *message != '\0')
        return QString::fromUtf8(message);
    return QString::fromUtf8(rh_err_str(err));
}

bool validateContent(ConfigKind kind, const QString &path, QString *error,
                     QStringList *warnings)
{
    const QByteArray p = path.toUtf8();
    gchar *message = nullptr;
    RhErr err = RH_OK;

    switch (kind) {
    case ConfigKind::PlatformRules: {
        RhPlatformRules *rules = rh_platform_rules_load(p.constData(), &err, &message);
        if (rules != nullptr) {
            const GPtrArray *collected = rh_platform_rules_warnings(rules);
            if (collected != nullptr) {
                for (guint i = 0; i < collected->len; i++)
                    warnings->append(QString::fromUtf8(
                        static_cast<const char *>(g_ptr_array_index(collected, i))));
            }
            rh_platform_rules_free(rules);
            g_free(message);
            return true;
        }
        break;
    }
    case ConfigKind::DatSources: {
        GPtrArray *sources = nullptr;
        err = rh_dat_sources_load(p.constData(), &sources, &message);
        if (err == RH_OK && sources != nullptr) {
            g_ptr_array_unref(sources);
            g_free(message);
            return true;
        }
        break;
    }
    case ConfigKind::FrontendSpec: {
        RhExportSpec *spec = rh_export_spec_load(p.constData(), &err, &message);
        if (spec != nullptr) {
            rh_export_spec_free(spec);
            g_free(message);
            return true;
        }
        break;
    }
    }

    *error = errorText(message, err);
    g_free(message);
    return false;
}

} // namespace

ConfigEditorDialog::ConfigEditorDialog(ConfigKind kind, const QString &targetPath,
                                       const QString &templatePath,
                                       const QString &title, QWidget *parent)
    : QDialog(parent),
      m_kind(kind),
      m_targetPath(targetPath),
      m_templatePath(templatePath)
{
    setWindowTitle(title);
    resize(780, 560);

    auto *pathLabel = new QLabel(
        tr("Saved to: %1").arg(QDir::toNativeSeparators(m_targetPath)), this);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pathLabel->setWordWrap(true);

    m_text = new QPlainTextEdit(this);
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_text->setTabStopDistance(32);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);

    const QString content = QFileInfo::exists(m_targetPath)
        ? readFile(m_targetPath)
        : readFile(m_templatePath);
    m_text->setPlainText(content);

    QString note;
    switch (m_kind) {
    case ConfigKind::PlatformRules:
        note = tr("Platform rules are reloaded after restarting the program.");
        break;
    case ConfigKind::DatSources:
        note = tr("The DAT source list is reloaded the next time the DAT dialog opens.");
        break;
    case ConfigKind::FrontendSpec:
        note = tr("The front-end spec is reloaded the next time the export dialog opens.");
        break;
    }
    auto *noteLabel = new QLabel(note, this);
    noteLabel->setWordWrap(true);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(this);
    auto *saveButton = buttons->addButton(tr("Save"), QDialogButtonBox::ActionRole);
    saveButton->setDefault(true);
    buttons->addButton(tr("Restore Template"), QDialogButtonBox::ResetRole);
    buttons->addButton(QDialogButtonBox::Cancel);
    rh_ui::localizeStandardButtons(buttons);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(pathLabel);
    layout->addWidget(m_text, 1);
    layout->addWidget(noteLabel);
    layout->addWidget(m_status);
    layout->addWidget(buttons);

    connect(saveButton, &QPushButton::clicked, this, &ConfigEditorDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::clicked, this, [this, buttons](QAbstractButton *button) {
        if (buttons->buttonRole(button) == QDialogButtonBox::ResetRole)
            restoreTemplate();
    });
}

QString ConfigEditorDialog::readFile(const QString &path) const
{
    if (path.isEmpty())
        return QString();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    return QString::fromUtf8(file.readAll());
}

void ConfigEditorDialog::restoreTemplate()
{
    const QString content = readFile(m_templatePath);
    if (content.isEmpty()) {
        QMessageBox::warning(this, tr("Restore Template"),
                             tr("The factory template could not be read: %1")
                                 .arg(QDir::toNativeSeparators(m_templatePath)));
        return;
    }
    m_text->setPlainText(content);
    m_status->setText(tr("Factory template loaded. Save to apply it as the user override."));
}

void ConfigEditorDialog::save()
{
    const QString content = m_text->toPlainText();
    const QString dir = QFileInfo(m_targetPath).absolutePath();
    if (!QDir().mkpath(dir)) {
        QMessageBox::warning(this, tr("Save Configuration"),
                             tr("Cannot create the configuration directory: %1")
                                 .arg(QDir::toNativeSeparators(dir)));
        return;
    }

    /* 先写临时文件校验，避免把语法错误写进生效文件。 */
    QTemporaryFile probe(QDir(dir).filePath(QStringLiteral(".rh-validate-XXXXXX")));
    if (!probe.open()) {
        QMessageBox::warning(this, tr("Save Configuration"),
                             tr("Cannot write a temporary file in %1")
                                 .arg(QDir::toNativeSeparators(dir)));
        return;
    }
    probe.write(content.toUtf8());
    probe.flush();
    const QString probePath = probe.fileName();
    probe.close();

    QString error;
    QStringList warnings;
    if (!validateContent(m_kind, probePath, &error, &warnings)) {
        probe.remove();
        /* 校验用的是临时文件，报错里的路径要换回用户正在编辑的目标文件。 */
        error.replace(probePath, QDir::toNativeSeparators(m_targetPath));
        QMessageBox::warning(this, tr("Invalid Configuration"),
                             tr("The configuration was not saved: %1").arg(error));
        return;
    }
    probe.remove();

    /* 未知字段不阻断保存（兼容旧文件/新字段），但要让用户知道它们被忽略了。 */
    if (!warnings.isEmpty()) {
        QStringList shown;
        for (const QString &warning : warnings) {
            QString text = warning;
            text.replace(probePath, QDir::toNativeSeparators(m_targetPath));
            shown.append(text);
        }
        const auto answer = QMessageBox::question(
            this, tr("Unrecognized Fields"),
            tr("These fields are not recognized and will be ignored:\n\n%1\n\n"
               "Save anyway?")
                .arg(shown.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes)
            return;
    }

    /* 不按 Text 模式写：Windows 上它会把 '\n' 转成 "\r\n"，核心解析器按行
     * 比较段名时会带上 '\r'，前端规格会因此整份读不出来（导出随即失败）。 */
    QSaveFile out(m_targetPath);
    if (!out.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("Save Configuration"),
                             tr("Cannot write %1")
                                 .arg(QDir::toNativeSeparators(m_targetPath)));
        return;
    }
    out.write(content.toUtf8());
    if (!out.commit()) {
        QMessageBox::warning(this, tr("Save Configuration"),
                             tr("Cannot write %1")
                                 .arg(QDir::toNativeSeparators(m_targetPath)));
        return;
    }

    m_status->setText(tr("Saved: %1").arg(QDir::toNativeSeparators(m_targetPath)));
    accept();
}
