#include "dat-dialog.h"

#include <sys/stat.h>

#include <algorithm>

#include <QCheckBox>
#include <QCloseEvent>
#include <QFile>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <glib/gstdio.h>

#include "table-utils.h"

DatFetchThread::DatFetchThread(GPtrArray *sources, const QString &dir,
                               const QString &dbPath, bool checkOnly,
                               bool importAfter, const QVector<int> &rows,
                               QObject *parent)
    : QThread(parent), m_sources(sources), m_dir(dir), m_dbPath(dbPath),
      m_checkOnly(checkOnly), m_importAfter(importAfter), m_rows(rows)
{
}

void DatFetchThread::requestCancel()
{
    m_cancel.store(true);
}

bool DatFetchThread::isCancelled() const
{
    return m_cancel.load();
}

namespace {

struct FetchCtx {
    DatFetchThread *thread;
    int row;
    int lastPercent;
};

gboolean fetch_progress(const gchar *url, guint64 done, guint64 total,
                        gpointer data)
{
    (void)url;
    FetchCtx *ctx = static_cast<FetchCtx *>(data);
    if (ctx->thread->isCancelled())
        return FALSE;
    if (total == 0)
        return TRUE;
    int percent = static_cast<int>(done * 100 / total);
    if (percent != ctx->lastPercent) {
        ctx->lastPercent = percent;
        ctx->thread->rowProgress(ctx->row, percent);
    }
    return TRUE;
}

} // namespace

void DatFetchThread::run()
{
    RhStore *store = nullptr;
    if (m_importAfter) {
        RhErr err = RH_OK;
        store = store_open(m_dbPath.toUtf8().constData(), &err);
        if (store == nullptr) {
            emit failedToStart(tr("Cannot open the library: %1")
                                   .arg(QString::fromUtf8(rh_err_str(err))));
            emit finishedSummary(0, 0, 0, false, m_checkOnly);
            return;
        }
    }

    int updated = 0;
    int unchanged = 0;
    int available = 0;
    int failed = 0;
    bool cancelled = false;
    const int plannedCount = m_rows.isEmpty() ? static_cast<int>(m_sources->len)
                                              : m_rows.size();

    for (int i = 0; i < plannedCount; i++) {
        if (m_cancel.load()) {
            cancelled = true;
            break;
        }

        const int row = m_rows.isEmpty() ? i : m_rows[i];
        const RhDatSource *source =
            static_cast<const RhDatSource *>(g_ptr_array_index(m_sources, row));

        RhDatFetchOptions options = { 0 };
        options.check_only = m_checkOnly;
        FetchCtx ctx = { this, row, -1 };
        options.progress = fetch_progress;
        options.user_data = &ctx;

        RhDatFetchResult result;
        RhErr err = rh_dat_fetch(source, m_dir.toUtf8().constData(), &options,
                                 &result);

        if (err == RH_ERR_CANCELLED) {
            rh_dat_fetch_result_clear(&result);
            cancelled = true;
            break;
        }
        if (err != RH_OK) {
            failed++;
            QString detail = result.message != nullptr
                ? QString::fromUtf8(result.message)
                : QString::fromUtf8(rh_err_str(err));
            emit rowStatus(row, tr("Failed: %1").arg(detail));
            rh_dat_fetch_result_clear(&result);
            emit rowDone(row);
            continue;
        }

        if (m_checkOnly) {
            if (result.changed) {
                available++;
                emit rowStatus(row, tr("Update available (%1)")
                                        .arg(rh_ui::formatSize(
                                            static_cast<qint64>(result.bytes))));
            } else {
                unchanged++;
                emit rowStatus(row, tr("Up to date"));
            }
        } else if (result.installed) {
            updated++;
            emit rowStatus(row, tr("Updated (%1)").arg(
                rh_ui::formatSize(static_cast<qint64>(result.bytes))));
        } else {
            unchanged++;
            emit rowStatus(row, tr("Up to date"));
        }

        if (!m_checkOnly && m_importAfter && store != nullptr) {
            RhDatImportOptions importOptions = { 0 };
            importOptions.platform = source->platform;
            importOptions.dat_name = source->name;
            RhDatImportStats stats;
            rh_dat_import_stats_clear(&stats);
            RhErr importErr = rh_dat_import(store, result.path, &importOptions,
                                            &stats);
            if (importErr != RH_OK) {
                failed++;
                emit rowStatus(row, tr("Index failed: %1")
                                        .arg(QString::fromUtf8(
                                            rh_err_str(importErr))));
            } else if (!stats.unchanged) {
                emit rowStatus(row, tr("Indexed %1 entries")
                                        .arg(QString::number(stats.entry_count)));
            }
        }

        rh_dat_fetch_result_clear(&result);
        emit rowDone(row);
    }

    if (store != nullptr)
        store_close(store);
    emit finishedSummary(m_checkOnly ? unchanged : updated, available, failed,
                         cancelled, m_checkOnly);
}

DatDialog::DatDialog(const QString &dbPath, QWidget *parent)
    : QDialog(parent), m_dbPath(dbPath)
{
    setWindowTitle(tr("DAT Sources"));
    resize(820, 520);

    m_manifest = rh_dat_sources_default_path();
    gchar *dir = rh_path_dat_cache_dir();
    m_dir = QString::fromUtf8(dir);
    g_free(dir);

    m_manifestLabel = new QLabel(this);
    m_manifestLabel->setWordWrap(true);
    m_manifestLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_table = new QTableWidget(0, 4, this);
    m_table->setHorizontalHeaderLabels(
        { tr("Platform"), tr("Name"), tr("Local file"), tr("Result") });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignCenter);

    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 1);
    m_progress->setValue(0);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);

    m_importCheck = new QCheckBox(tr("Import into the library after download"), this);
    m_importCheck->setChecked(true);

    m_checkButton = new QPushButton(tr("Check for Updates"), this);
    m_updateButton = new QPushButton(tr("Download and Update"), this);
    m_downloadButton = new QPushButton(tr("Download Selected"), this);
    m_downloadButton->setToolTip(
        tr("Download or update only the rows selected above."));
    m_deleteButton = new QPushButton(tr("Delete Local File"), this);
    m_deleteButton->setToolTip(
        tr("Delete the downloaded DAT file from disk. Indexed checksums "
           "already imported into the library are kept."));
    m_cancelButton = new QPushButton(tr("Cancel"), this);
    m_closeButton = new QPushButton(tr("Close"), this);
    m_backgroundButton = new QPushButton(tr("Run in Background"), this);
    m_backgroundButton->setToolTip(
        tr("Keep downloading and close this window; reopen it from "
           "Settings ▸ DAT Downloads."));
    m_backgroundButton->setEnabled(false);
    m_cancelButton->setEnabled(false);
    m_downloadButton->setEnabled(false);
    m_deleteButton->setEnabled(false);

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_importCheck);
    buttons->addStretch();
    buttons->addWidget(m_checkButton);
    buttons->addWidget(m_updateButton);
    buttons->addWidget(m_downloadButton);
    buttons->addWidget(m_deleteButton);
    buttons->addWidget(m_backgroundButton);
    buttons->addWidget(m_cancelButton);
    buttons->addWidget(m_closeButton);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_manifestLabel);
    layout->addWidget(m_table, 1);
    layout->addWidget(m_progress);
    layout->addWidget(m_status);
    layout->addLayout(buttons);

    connect(m_checkButton, &QPushButton::clicked, this, &DatDialog::checkAll);
    connect(m_updateButton, &QPushButton::clicked, this, &DatDialog::updateAll);
    connect(m_downloadButton, &QPushButton::clicked, this,
            &DatDialog::downloadSelected);
    connect(m_deleteButton, &QPushButton::clicked, this,
            &DatDialog::deleteSelected);
    connect(m_cancelButton, &QPushButton::clicked, this, &DatDialog::cancel);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::close);
    connect(m_backgroundButton, &QPushButton::clicked, this, &QWidget::hide);
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this]() { updateSelectionState(); });

    populate();
}

DatDialog::~DatDialog()
{
    stopThread();
    if (m_sources != nullptr)
        g_ptr_array_unref(m_sources);
    g_free(m_manifest);
}

void DatDialog::populate()
{
    if (m_manifest == nullptr) {
        m_manifestLabel->setText(tr("DAT source manifest not found. "
                                    "Create ~/.config/rom-hamster/dats/sources.conf "
                                    "or set ROM_HAMSTER_DAT_SOURCES."));
        m_checkButton->setEnabled(false);
        m_updateButton->setEnabled(false);
        return;
    }

    m_manifestLabel->setText(tr("Manifest: %1").arg(QString::fromUtf8(m_manifest)));

    gchar *message = nullptr;
    RhErr err = rh_dat_sources_load(m_manifest, &m_sources, &message);
    if (err != RH_OK) {
        m_manifestLabel->setText(tr("Cannot load DAT sources: %1")
                                     .arg(message != nullptr
                                              ? QString::fromUtf8(message)
                                              : QString::fromUtf8(rh_err_str(err))));
        g_free(message);
        m_checkButton->setEnabled(false);
        m_updateButton->setEnabled(false);
        return;
    }
    g_free(message);

    m_table->setRowCount(static_cast<int>(m_sources->len));
    for (guint i = 0; i < m_sources->len; i++) {
        const RhDatSource *source =
            static_cast<const RhDatSource *>(g_ptr_array_index(m_sources, i));
        const int row = static_cast<int>(i);
        const QString platform = QString::fromUtf8(source->platform);
        const QString name = source->name != nullptr
            ? QString::fromUtf8(source->name) : QString();

        gchar *path = g_build_filename(m_dir.toUtf8().constData(), source->file, NULL);
        QString local = tr("Not downloaded");
        GStatBuf st;
        if (g_stat(path, &st) == 0 && (st.st_mode & S_IFREG) != 0)
            local = rh_ui::formatSize(static_cast<qint64>(st.st_size));
        g_free(path);

        m_table->setItem(row, 0, new QTableWidgetItem(platform));
        m_table->setItem(row, 1, new QTableWidgetItem(name));
        m_table->setItem(row, 2, new QTableWidgetItem(local));
        m_table->setItem(row, 3, new QTableWidgetItem(QString()));
    }
    rh_ui::applyTableLayout(m_table, 360);
    updateSelectionState();
}

QVector<int> DatDialog::selectedRows() const
{
    QVector<int> rows;
    if (m_table->selectionModel() == nullptr)
        return rows;
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    for (const QModelIndex &index : selected)
        rows.append(index.row());
    std::sort(rows.begin(), rows.end());
    return rows;
}

/* 选中行决定「下载选中」「删除本地文件」是否可用。 */
void DatDialog::updateSelectionState()
{
    const QVector<int> rows = selectedRows();
    const bool idle = m_thread == nullptr;
    m_downloadButton->setEnabled(idle && !rows.isEmpty()
                                 && rh_dat_fetch_supported());

    bool anyLocal = false;
    for (int row : rows) {
        if (m_sources == nullptr || row < 0
            || static_cast<guint>(row) >= m_sources->len)
            continue;
        const RhDatSource *source = static_cast<const RhDatSource *>(
            g_ptr_array_index(m_sources, static_cast<guint>(row)));
        gchar *path = g_build_filename(m_dir.toUtf8().constData(), source->file,
                                       NULL);
        GStatBuf st;
        if (g_stat(path, &st) == 0 && (st.st_mode & S_IFREG) != 0)
            anyLocal = true;
        g_free(path);
        if (anyLocal)
            break;
    }
    m_deleteButton->setEnabled(idle && anyLocal);
}

void DatDialog::downloadSelected()
{
    start(false, m_importCheck->isChecked(), selectedRows());
}

void DatDialog::deleteSelected()
{
    const QVector<int> rows = selectedRows();
    if (rows.isEmpty() || m_sources == nullptr)
        return;

    QStringList files;
    for (int row : rows) {
        if (static_cast<guint>(row) >= m_sources->len)
            continue;
        const RhDatSource *source = static_cast<const RhDatSource *>(
            g_ptr_array_index(m_sources, static_cast<guint>(row)));
        gchar *path = g_build_filename(m_dir.toUtf8().constData(), source->file,
                                       NULL);
        GStatBuf st;
        if (g_stat(path, &st) == 0 && (st.st_mode & S_IFREG) != 0)
            files << QString::fromUtf8(path);
        g_free(path);
    }
    if (files.isEmpty()) {
        m_deleteButton->setEnabled(false);
        return;
    }

    const auto answer = QMessageBox::question(
        this, tr("Delete Local DAT"),
        tr("Delete %1 downloaded DAT file(s) from disk?\n\n%2\n\n"
           "Checksums already indexed in the library are kept.")
            .arg(files.size())
            .arg(files.join(QLatin1Char('\n'))),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;

    int removed = 0;
    for (const QString &path : files) {
        if (QFile::remove(path))
            removed++;
        QFile::remove(path + QStringLiteral(".part"));
    }
    for (int row : rows) {
        if (static_cast<guint>(row) >= m_sources->len)
            continue;
        const RhDatSource *source = static_cast<const RhDatSource *>(
            g_ptr_array_index(m_sources, static_cast<guint>(row)));
        gchar *path = g_build_filename(m_dir.toUtf8().constData(), source->file,
                                       NULL);
        GStatBuf st;
        const bool exists = g_stat(path, &st) == 0;
        g_free(path);
        if (!exists && m_table->item(row, 2) != nullptr)
            m_table->item(row, 2)->setText(tr("Not downloaded"));
    }
    m_status->setText(tr("Deleted %1 local DAT file(s)").arg(removed));
    updateSelectionState();
}

void DatDialog::checkAll()
{
    start(true, false);
}

void DatDialog::updateAll()
{
    start(false, m_importCheck->isChecked());
}

void DatDialog::start(bool checkOnly, bool importAfter, const QVector<int> &rows)
{
    if (m_sources == nullptr || m_sources->len == 0 || m_thread != nullptr)
        return;
    if (!rh_dat_fetch_supported()) {
        QMessageBox::warning(this, tr("DAT Sources"),
                             tr("This build has no DAT download support."));
        return;
    }

    const QVector<int> plan = rows.isEmpty() ? QVector<int>() : rows;
    const int plannedCount = plan.isEmpty() ? static_cast<int>(m_sources->len)
                                            : plan.size();
    for (int i = 0; i < plannedCount; i++) {
        const int row = plan.isEmpty() ? i : plan[i];
        if (m_table->item(row, 3) != nullptr)
            m_table->item(row, 3)->setText(QString());
    }

    m_progress->setRange(0, plannedCount);
    m_progress->setValue(0);
    m_status->setText(checkOnly ? tr("Checking…") : tr("Downloading…"));
    setRunning(true);

    m_thread = new DatFetchThread(m_sources, m_dir, m_dbPath, checkOnly,
                                  importAfter, plan, this);
    connect(m_thread, &DatFetchThread::rowStatus, this, &DatDialog::rowStatus);
    connect(m_thread, &DatFetchThread::rowProgress, this, &DatDialog::rowProgress);
    connect(m_thread, &DatFetchThread::rowDone, this, &DatDialog::rowDone);
    connect(m_thread, &DatFetchThread::finishedSummary, this,
            &DatDialog::finishedSummary);
    connect(m_thread, &DatFetchThread::failedToStart, this,
            &DatDialog::failedToStart);
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    m_thread->start();
}

void DatDialog::cancel()
{
    if (m_thread != nullptr)
        m_thread->requestCancel();
}

void DatDialog::rowStatus(int row, const QString &text)
{
    if (row >= 0 && row < m_table->rowCount() && m_table->item(row, 3) != nullptr) {
        m_table->item(row, 3)->setText(text);
        m_table->item(row, 3)->setTextAlignment(Qt::AlignCenter);
        m_table->resizeColumnToContents(3);
    }
}

void DatDialog::rowProgress(int row, int percent)
{
    if (row >= 0 && row < m_table->rowCount())
        m_status->setText(tr("%1: %2%")
                              .arg(m_table->item(row, 0)->text())
                              .arg(percent));
}

void DatDialog::rowDone(int row)
{
    (void)row;
    m_progress->setValue(m_progress->value() + 1);
}

void DatDialog::finishedSummary(int updated, int available, int failed,
                                bool cancelled, bool checkOnly)
{
    m_thread = nullptr;
    setRunning(false);
    m_progress->setValue(m_progress->maximum());

    QString text;
    if (checkOnly) {
        text = tr("Check finished: %1 update(s), %2 up to date, %3 failed")
                   .arg(available)
                   .arg(updated)
                   .arg(failed);
    } else {
        text = tr("Update finished: %1 updated, %2 failed")
                   .arg(updated)
                   .arg(failed);
    }
    if (cancelled)
        text += tr(" (cancelled)");
    m_status->setText(text);

    /* 后台下载完成：把窗口拉回前台，用户不用回来找。 */
    if (isHidden()) {
        show();
        raise();
        activateWindow();
    }
}

void DatDialog::failedToStart(const QString &message)
{
    QMessageBox::warning(this, tr("DAT Sources"), message);
}

void DatDialog::setRunning(bool running)
{
    m_checkButton->setEnabled(!running);
    m_updateButton->setEnabled(!running);
    m_importCheck->setEnabled(!running);
    m_cancelButton->setEnabled(running);
    m_closeButton->setEnabled(!running);
    /* 「后台运行」常驻：空闲时灰掉，下载中可用。 */
    m_backgroundButton->setEnabled(running);
    updateSelectionState();
}

void DatDialog::stopThread()
{
    if (m_thread == nullptr)
        return;
    m_thread->requestCancel();
    m_thread->wait();
    m_thread = nullptr;
}

void DatDialog::closeEvent(QCloseEvent *event)
{
    /* 下载中关闭窗口 = 切到后台继续下载：从菜单「DAT 下载」可以再打开。
     * 真要中止请点「取消」。 */
    if (m_thread != nullptr) {
        hide();
        event->ignore();
        return;
    }
    event->accept();
}
