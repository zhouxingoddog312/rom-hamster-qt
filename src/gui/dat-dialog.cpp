#include "dat-dialog.h"

#include <sys/stat.h>

#include <algorithm>

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QUrl>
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

/*
 * 首列复选框居中。Qt 默认把勾选指示器贴在单元格左边，textAlignment 只管文字，
 * 因此这里自己画：背景/选中态交给原样式，指示器单独画到单元格中央。
 */
class CenteredCheckDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        QStyle *style = opt.widget != nullptr ? opt.widget->style()
                                              : QApplication::style();
        const QSize checkSize =
            style->subElementRect(QStyle::SE_ItemViewItemCheckIndicator, &opt,
                                  opt.widget).size();

        QStyleOptionViewItem background(opt);
        background.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        style->drawControl(QStyle::CE_ItemViewItem, &background, painter,
                           opt.widget);

        if (checkSize.isEmpty())
            return;
        QStyleOptionViewItem check(opt);
        check.rect = QRect(opt.rect.center().x() - checkSize.width() / 2,
                           opt.rect.center().y() - checkSize.height() / 2,
                           checkSize.width(), checkSize.height());
        /* 勾选状态必须写进 state，样式（尤其 Windows）才画得出对钩/半选块。 */
        check.state &= ~(QStyle::State_Off | QStyle::State_On |
                         QStyle::State_NoChange | QStyle::State_HasFocus);
        switch (opt.checkState) {
        case Qt::Unchecked: check.state |= QStyle::State_Off; break;
        case Qt::PartiallyChecked: check.state |= QStyle::State_NoChange; break;
        case Qt::Checked: check.state |= QStyle::State_On; break;
        }
        style->drawPrimitive(QStyle::PE_IndicatorItemViewItemCheck, &check,
                             painter, opt.widget);
    }
};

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

DatDialog::DatDialog(const QString &dbPath, const RhPlatformRules *rules,
                     QWidget *parent)
    : QDialog(parent), m_dbPath(dbPath), m_rules(rules)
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

    m_selectAll = new QCheckBox(tr("Select all"), this);
    /* 只允许在「全勾 / 全不勾」之间切换；半选仅由程序反映各行勾选情况，
     * 用户点不出半选态（半选对用户没有可执行动作）。 */
    m_selectAll->setTristate(false);
    m_selectAll->setCheckState(Qt::Unchecked);

    m_table = new QTableWidget(0, 5, this);
    m_table->setHorizontalHeaderLabels({tr("Select"), tr("Platform"), tr("Name"),
                                        tr("Local file"), tr("Result")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignCenter);
    m_table->setItemDelegateForColumn(0, new CenteredCheckDelegate(m_table));

    auto *top = new QHBoxLayout;
    top->addWidget(m_selectAll);
    top->addStretch();

    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 1);
    m_progress->setValue(0);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);

    m_updateButton = new QPushButton(tr("Update Selected"), this);
    m_updateButton->setToolTip(
        tr("Download and update the checked platforms. DATs that are already "
           "up to date are skipped."));
    m_updateButton->setDefault(true);
    m_deleteButton = new QPushButton(tr("Delete Selected Files"), this);
    m_deleteButton->setToolTip(
        tr("Delete the downloaded DAT files of the checked platforms; "
           "checksums already indexed in the library are kept."));
    /* 允许用户自己把下好的 DAT 放进这个目录：给一个直达入口，省得找路径。 */
    auto *openDirButton = new QPushButton(tr("Open DAT Folder"), this);
    openDirButton->setToolTip(
        tr("Open the DAT cache folder. Files you put there yourself are picked "
           "up when this window is opened."));
    connect(openDirButton, &QPushButton::clicked, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_dir));
    });
    /* 与命令行 dat import 对等：放进 dats 目录的文件在这里补建索引。 */
    m_indexButton = new QPushButton(tr("Index Local DAT"), this);
    m_indexButton->setToolTip(
        tr("Build library index for DAT files placed in the DAT folder but "
           "not indexed yet."));
    m_cancelButton = new QPushButton(tr("Cancel Download"), this);
    m_closeButton = new QPushButton(tr("Close"), this);
    m_closeButton->setToolTip(tr("Close this window."));
    m_cancelButton->setEnabled(false);
    m_updateButton->setEnabled(false);
    m_deleteButton->setEnabled(false);

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_updateButton);
    buttons->addWidget(m_deleteButton);
    buttons->addWidget(m_indexButton);
    buttons->addWidget(openDirButton);
    buttons->addStretch();
    buttons->addWidget(m_cancelButton);
    buttons->addWidget(m_closeButton);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_manifestLabel);
    layout->addLayout(top);
    layout->addWidget(m_table, 1);
    layout->addWidget(m_progress);
    layout->addWidget(m_status);
    layout->addLayout(buttons);

    connect(m_updateButton, &QPushButton::clicked, this, &DatDialog::updateSelected);
    connect(m_deleteButton, &QPushButton::clicked, this, &DatDialog::deleteSelected);
    connect(m_indexButton, &QPushButton::clicked, this, &DatDialog::indexLocalDat);
    connect(m_cancelButton, &QPushButton::clicked, this, &DatDialog::cancel);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::close);
    connect(m_selectAll, &QCheckBox::clicked, this, [this](bool checked) {
        (void)checked;
        if (m_updatingChecks)
            return;
        /* 以"当前是否已全勾"决定这次点击的结果，半选或部分勾选时点击 = 全勾。 */
        const bool allChecked = m_table->rowCount() > 0
            && checkedRows().size() == m_table->rowCount();
        m_updatingChecks = true;
        for (int row = 0; row < m_table->rowCount(); row++) {
            if (QTableWidgetItem *item = m_table->item(row, 0))
                item->setCheckState(allChecked ? Qt::Unchecked : Qt::Checked);
        }
        m_updatingChecks = false;
        updateSelectionState();
    });
    connect(m_table, &QTableWidget::cellClicked, this, [this](int row, int col) {
        /* 点行内任意位置（含首列复选框）都等于勾选/取消该行。 */
        (void)col;
        QTableWidgetItem *item = m_table->item(row, 0);
        if (item == nullptr)
            return;
        item->setCheckState(item->checkState() == Qt::Checked ? Qt::Unchecked
                                                              : Qt::Checked);
    });
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (m_updatingChecks || item == nullptr || item->column() != 0)
            return;
        updateSelectionState();
    });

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
        m_selectAll->setEnabled(false);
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
        m_selectAll->setEnabled(false);
        return;
    }
    g_free(message);

    m_table->setRowCount(static_cast<int>(m_sources->len));
    int localCount = 0;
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
        /* 每次打开对话框都按磁盘现状重扫：用户自己放进去的 DAT 也照样算已下载。 */
        if (g_stat(path, &st) == 0 && (st.st_mode & S_IFREG) != 0) {
            local = rh_ui::formatSize(static_cast<qint64>(st.st_size));
            localCount++;
        }
        g_free(path);

        auto *check = new QTableWidgetItem;
        /* 不带 ItemIsUserCheckable：勾选完全由 cellClicked 统一处理，
         * 否则点在复选框上会原生翻转一次、再被我们的槽翻转回去。 */
        check->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        check->setCheckState(Qt::Unchecked);
        m_table->setItem(row, 0, check);
        m_table->setItem(row, 1, new QTableWidgetItem(platform));
        m_table->setItem(row, 2, new QTableWidgetItem(name));
        m_table->setItem(row, 3, new QTableWidgetItem(local));
        m_table->setItem(row, 4, new QTableWidgetItem(QString()));
    }
    rh_ui::applyTableLayout(m_table, 360);
    m_table->setColumnWidth(0, 52);
    m_status->setText(tr("Click a row (or its checkbox) to check the platform, "
                         "then click “Update Selected”. "
                         "Found %1 of %2 DAT file(s) in %3.")
                          .arg(localCount)
                          .arg(static_cast<int>(m_sources->len))
                          .arg(QDir::toNativeSeparators(m_dir)));
    updateSelectionState();
}

QVector<int> DatDialog::checkedRows() const
{
    QVector<int> rows;
    for (int row = 0; row < m_table->rowCount(); row++) {
        if (const QTableWidgetItem *item = m_table->item(row, 0)) {
            if (item->checkState() == Qt::Checked)
                rows.append(row);
        }
    }
    return rows;
}

/* 勾选情况决定「更新选中」「删除选中文件」是否可用，并同步全选框三态。 */
void DatDialog::updateSelectionState()
{
    const QVector<int> rows = checkedRows();
    const bool idle = m_thread == nullptr;
    m_updateButton->setEnabled(idle && !rows.isEmpty()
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

    if (!m_updatingChecks) {
        m_updatingChecks = true;
        const int total = m_table->rowCount();
        if (rows.isEmpty())
            m_selectAll->setCheckState(Qt::Unchecked);
        else if (rows.size() == total)
            m_selectAll->setCheckState(Qt::Checked);
        else
            m_selectAll->setCheckState(Qt::PartiallyChecked);
        m_updatingChecks = false;
    }
}

void DatDialog::updateSelected()
{
    const QVector<int> rows = checkedRows();
    if (rows.isEmpty()) {
        QMessageBox::information(this, tr("DAT Sources"),
                                 tr("Check at least one platform first."));
        return;
    }
    start(false, true, rows);
}

/* 用户自己放进 dats 目录的 DAT：补建索引。与 CLI 的 dat import 等价，
 * 只是平台从清单里推断、推断不出时让用户选。 */
/* DAT 文件自身的 SHA1（小写）。用于「同一份内容只保留一条索引」：
 * 目录里同内容异名的副本如果也去导入，会把当前那条索引顶掉。 */
static bool dat_file_sha1(const QString &path, QString *out)
{
    RhHashOptions options = {};
    options.flags = RH_HASH_SHA1;
    RhHashResult hash;
    const QByteArray utf8 = path.toUtf8();
    if (rh_hash_file(utf8.constData(), &options, &hash) != RH_OK ||
        !hash.has_sha1)
        return false;
    *out = QString::fromLatin1(hash.sha1).toLower();
    return true;
}

void DatDialog::indexLocalDat()
{
    QDir dir(m_dir);
    if (!dir.exists()) {
        QMessageBox::information(
            this, tr("DAT Sources"),
            tr("The DAT folder does not exist yet: %1")
                .arg(QDir::toNativeSeparators(m_dir)));
        return;
    }

    QStringList platforms;
    for (guint i = 0; m_sources != nullptr && i < m_sources->len; i++) {
        const RhDatSource *source = static_cast<const RhDatSource *>(
            g_ptr_array_index(m_sources, i));
        const QString platform = QString::fromUtf8(source->platform);
        if (!platform.isEmpty() && !platforms.contains(platform))
            platforms.append(platform);
    }
    platforms.sort();
    /* 源清单只覆盖「有下载地址」的平台；用户自己放进 dats 目录的 DAT 可能
     * 属于清单里没有的平台（如 gb）。清单里的排在前面（常用、顺序熟悉），
     * 其余按 ID 追加在后面，避免一上来就是上百项。 */
    const GPtrArray *known =
        m_rules != nullptr ? rh_platform_all(m_rules) : nullptr;
    QStringList extra;
    for (guint i = 0; known != nullptr && i < known->len; i++) {
        const RhPlatform *platform =
            static_cast<const RhPlatform *>(g_ptr_array_index(known, i));
        if (platform->id == nullptr || platform->id[0] == '\0')
            continue;
        const QString id = QString::fromUtf8(platform->id);
        if (!platforms.contains(id) && !extra.contains(id))
            extra.append(id);
    }
    extra.sort();
    platforms.append(extra);
    if (platforms.isEmpty()) {
        QMessageBox::information(
            this, tr("DAT Sources"),
            tr("No platform list is available. Reload the DAT sources first."));
        return;
    }

    RhErr err = RH_OK;
    const QByteArray db = m_dbPath.toUtf8();
    RhStore *store = store_open(db.constData(), &err);
    if (store == nullptr) {
        QMessageBox::warning(this, tr("DAT Sources"),
                             tr("Cannot open the library: %1")
                                 .arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }

    /* 已经索引过的路径不再重复导入；同一份内容已有一条索引时也跳过。
     * 后者是必需的：库内同一内容只留一条记录，若把目录里同内容的另一份
     * 也导进去，当前那条会被顶掉，再点一次又反过来，来回抖动。 */
    QStringList indexed;
    QSet<QString> indexedContent;
    GPtrArray *rows = store_dat_list(store, &err);
    if (err == RH_OK) {
        for (guint i = 0; i < rows->len; i++) {
            const RhDatInfo *info = static_cast<const RhDatInfo *>(
                g_ptr_array_index(rows, i));
            if (info->path != nullptr)
                indexed.append(QDir::cleanPath(QString::fromUtf8(info->path)));
            if (info->file_sha1 != nullptr && info->file_sha1[0] != '\0')
                indexedContent.insert(QString::fromLatin1(info->file_sha1));
        }
    }
    g_ptr_array_unref(rows);

    const QFileInfoList files = dir.entryInfoList(
        {QStringLiteral("*.dat"), QStringLiteral("*.xml")}, QDir::Files,
        QDir::Name);

    int imported = 0;
    int failed = 0;
    int skipped = 0;
    int already = 0;
    QStringList details;
    for (const QFileInfo &file : files) {
        const QString abs = QDir::cleanPath(file.absoluteFilePath());
        if (indexed.contains(abs, Qt::CaseInsensitive)) {
            already++;
            continue;
        }

        QString contentSha1;
        const bool hashed = dat_file_sha1(abs, &contentSha1);
        if (hashed && indexedContent.contains(contentSha1)) {
            skipped++;
            details << tr("%1 → skipped (same content already indexed)")
                           .arg(file.fileName());
            continue;
        }

        /* 清单里有同名文件时用它的平台做默认值；否则默认第一项，由用户确认。 */
        QString guess;
        for (guint i = 0; m_sources != nullptr && i < m_sources->len; i++) {
            const RhDatSource *source = static_cast<const RhDatSource *>(
                g_ptr_array_index(m_sources, i));
            if (source->file != nullptr &&
                QString::fromUtf8(source->file)
                        .compare(file.fileName(), Qt::CaseInsensitive) == 0) {
                guess = QString::fromUtf8(source->platform);
                break;
            }
        }
        if (guess.isEmpty())
            guess = platforms.first();

        /* QInputDialog::getItem 的按钮走 Qt 自带文案（英文 OK/Cancel），
         * 这里自己建一个，标题、标签、按钮文案都走本程序的翻译。
         * 平台可能上百个，用列表视图比下拉框好找。 */
        QInputDialog pick(this);
        pick.setWindowTitle(tr("Specify Platform"));
        pick.setLabelText(tr("%1\n\nChoose the platform this DAT belongs to.")
                              .arg(file.fileName()));
        pick.setComboBoxItems(platforms);
        pick.setComboBoxEditable(false);
        pick.setOption(QInputDialog::UseListViewForComboBoxItems);
        pick.setTextValue(guess);
        pick.setOkButtonText(tr("OK"));
        pick.setCancelButtonText(tr("Cancel"));
        const QString platform =
            pick.exec() == QDialog::Accepted ? pick.textValue().trimmed()
                                             : QString();
        if (platform.isEmpty()) {
            skipped++;
            continue;
        }

        QByteArray platformUtf8 = platform.toUtf8();
        QByteArray pathUtf8 = abs.toUtf8();
        RhDatImportOptions options = {0};
        options.platform = platformUtf8.constData();
        RhDatImportStats stats;
        rh_dat_import_stats_clear(&stats);
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const RhErr rc = rh_dat_import(store, pathUtf8.constData(), &options,
                                       &stats);
        QApplication::restoreOverrideCursor();
        if (rc == RH_OK) {
            imported++;
            if (hashed)
                indexedContent.insert(contentSha1);
            details << tr("%1 → %2 (%3 entries)")
                           .arg(file.fileName(), platform)
                           .arg(stats.entry_count);
        } else {
            failed++;
            details << tr("%1 → failed: %2")
                           .arg(file.fileName(),
                                QString::fromUtf8(rh_err_str(rc)));
        }
    }

    store_close(store);

    QString summary = tr("Indexed %1 DAT file(s); %2 already indexed, "
                         "%3 skipped, %4 failed.")
                          .arg(imported).arg(already).arg(skipped).arg(failed);
    if (!details.isEmpty())
        summary += QStringLiteral("\n\n") + details.join(QLatin1Char('\n'));
    QMessageBox::information(this, tr("Index Local DAT"), summary);

    if (imported > 0) {
        populate();
        m_status->setText(tr("Library index updated from the DAT folder."));
        emit datIndexed();
    }
}

void DatDialog::deleteSelected()
{
    const QVector<int> rows = checkedRows();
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
        if (!exists && m_table->item(row, 3) != nullptr)
            m_table->item(row, 3)->setText(tr("Not downloaded"));
    }
    m_status->setText(tr("Deleted %1 local DAT file(s)").arg(removed));
    updateSelectionState();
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
        if (m_table->item(row, 4) != nullptr)
            m_table->item(row, 4)->setText(QString());
    }

    m_progress->setRange(0, plannedCount);
    m_progress->setValue(0);
    m_indexed = importAfter;
    m_status->setText(
        checkOnly ? tr("Checking…")
                  : tr("Downloading… Closing this window keeps the download "
                       "running in the background; reopen it from "
                       "Settings ▸ DAT Downloads."));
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
    if (row >= 0 && row < m_table->rowCount() && m_table->item(row, 4) != nullptr) {
        m_table->item(row, 4)->setText(text);
        m_table->item(row, 4)->setTextAlignment(Qt::AlignCenter);
        m_table->resizeColumnToContents(4);
    }
}

void DatDialog::rowProgress(int row, int percent)
{
    if (row >= 0 && row < m_table->rowCount())
        m_status->setText(tr("%1: %2%")
                              .arg(m_table->item(row, 1)->text())
                              .arg(percent));
}

void DatDialog::rowDone(int row)
{
    m_progress->setValue(m_progress->value() + 1);

    /* 每行结束重读一次磁盘：下载成功或「已是最新」后「本地文件」要立即显示
     * 实际大小，删除按钮的可用性也跟着刷新，不用重开对话框。 */
    if (m_sources == nullptr || row < 0
        || static_cast<guint>(row) >= m_sources->len)
        return;
    QTableWidgetItem *local = m_table->item(row, 3);
    if (local == nullptr)
        return;
    const RhDatSource *source = static_cast<const RhDatSource *>(
        g_ptr_array_index(m_sources, static_cast<guint>(row)));
    gchar *path = g_build_filename(m_dir.toUtf8().constData(), source->file, NULL);
    GStatBuf st;
    const bool exists = g_stat(path, &st) == 0 && (st.st_mode & S_IFREG) != 0;
    g_free(path);
    local->setText(exists ? rh_ui::formatSize(static_cast<qint64>(st.st_size))
                          : tr("Not downloaded"));
    local->setTextAlignment(Qt::AlignCenter);
    updateSelectionState();
}

void DatDialog::finishedSummary(int updated, int available, int failed,
                                bool cancelled, bool checkOnly)
{
    (void)available;
    (void)checkOnly;
    m_thread = nullptr;
    setRunning(false);
    m_progress->setValue(m_progress->maximum());

    QString text = tr("Update finished: %1 updated, %2 failed")
                       .arg(updated)
                       .arg(failed);
    if (cancelled)
        text += tr(" (cancelled)");
    m_status->setText(text);

    /* 后台下载完成：把窗口拉回前台，用户不用回来找。 */
    if (isHidden()) {
        show();
        raise();
        activateWindow();
    }
    if (m_indexed) {
        m_indexed = false;
        emit datIndexed();
    }
}

void DatDialog::failedToStart(const QString &message)
{
    QMessageBox::warning(this, tr("DAT Sources"), message);
}

void DatDialog::setRunning(bool running)
{
    /* 下载中只保留「取消下载」和「后台运行」：后台运行 = 窗口隐藏、下载继续，
     * 取消 = 真中止。空闲时右下角按钮就是普通的关闭。 */
    m_cancelButton->setEnabled(running);
    m_indexButton->setEnabled(!running);
    m_closeButton->setEnabled(true);
    m_closeButton->setText(running ? tr("Run in Background") : tr("Close"));
    m_closeButton->setToolTip(
        running ? tr("Hide this window and let the download continue in the "
                     "background; reopen it from Settings ▸ DAT Downloads.")
                : tr("Close this window."));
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
