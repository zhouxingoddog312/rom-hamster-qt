#include "import-dups-dialog.h"
#include "dialog-buttons.h"
#include "table-utils.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

int countDupCandidates(const RhImportPlan *plan)
{
    if (plan == nullptr)
        return 0;
    int count = 0;
    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *entry = static_cast<RhImportPlanEntry *>(
            g_ptr_array_index(plan->entries, i));
        if (entry->is_patch_bundle || entry->attach_kind != RH_ATTACH_NONE
            || entry->platform == nullptr
            || entry->game_dir == nullptr || entry->roms == nullptr)
            continue;
        count += static_cast<int>(entry->roms->len);
    }
    return count;
}

int countImportDuplicates(const RhImportPlan *plan)
{
    if (plan == nullptr)
        return 0;
    int count = 0;
    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *entry = static_cast<RhImportPlanEntry *>(
            g_ptr_array_index(plan->entries, i));
        if (entry->dups != nullptr)
            count += static_cast<int>(entry->dups->len);
    }
    return count;
}

ImportDupsDialog::ImportDupsDialog(const QVector<RhImportPlan *> &plans,
                                   QWidget *parent)
    : QDialog(parent), m_plans(plans)
{
    setWindowTitle(tr("Duplicate Files Found"));
    resize(900, 520);

    auto *hint = new QLabel(
        tr("These source files have the same content as files in the library "
           "or elsewhere in this import batch. Only duplicate copies that need "
           "a decision are listed; the original (or the first copy in this "
           "batch) is imported normally. Identical content does not necessarily "
           "mean the same game: choose where each ROM should go."),
        this);
    hint->setWordWrap(true);

    auto *bulk = new QComboBox(this);
    auto *applyAll = new QPushButton(tr("Apply to all"), this);

    auto *bulkRow = new QHBoxLayout();
    bulkRow->addWidget(new QLabel(tr("Set all to"), this));
    bulkRow->addWidget(bulk);
    bulkRow->addWidget(applyAll);
    bulkRow->addStretch(1);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(5);
    m_table->setHorizontalHeaderLabels(
        {tr("Source"), tr("Existing file"), tr("Size"),
         tr("File name similarity"),
         tr("Action")});
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setWordWrap(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignCenter);

    /* 处置下拉框放进居中容器，单元格宽度不够时由列宽按内容撑开。 */
    auto setActionWidget = [this](int row, QComboBox *action) {
        auto *wrap = new QWidget(m_table);
        auto *box = new QHBoxLayout(wrap);
        box->setContentsMargins(4, 0, 4, 0);
        box->addStretch(1);
        box->addWidget(action, 0, Qt::AlignCenter);
        box->addStretch(1);
        m_table->setCellWidget(row, 4, wrap);
    };

    for (RhImportPlan *plan : m_plans) {
        if (plan == nullptr)
            continue;
        for (guint i = 0; i < plan->entries->len; i++) {
            RhImportPlanEntry *entry = static_cast<RhImportPlanEntry *>(
                g_ptr_array_index(plan->entries, i));
            if (entry->dups == nullptr || entry->dups->len == 0)
                continue;

            /* 多碟条目：整套一行，按整套分类限制可选动作。 */
            RhImportDupSet set;
            if (rh_import_entry_dup_set(entry, &set)) {
                const int row = m_table->rowCount();
                m_table->insertRow(row);

                const QString entryName = entry->name != nullptr
                    ? QString::fromUtf8(entry->name) : QString();
                /* 类似度列只放真实相似度；“重复几张碟”放到来源列说明整套情况，
                 * 已有文件列逐行列出命中的具体 ROM（源文件 → 库内/本批文件）。 */
                QString source = tr("%1 (%2 discs, %3/%4 duplicated)")
                                     .arg(entryName)
                                     .arg(set.rom_total)
                                     .arg(set.dup_count)
                                     .arg(set.rom_total);
                QStringList existingLines;
                QStringList similarityLines;
                gint64 dupSize = 0;
                for (guint j = 0; j < entry->dups->len; j++) {
                    RhImportDup *dup = static_cast<RhImportDup *>(
                        g_ptr_array_index(entry->dups, j));
                    dupSize += dup->size;
                    QString srcFile;
                    if (dup->rom_index < entry->roms->len) {
                        srcFile = QString::fromUtf8(static_cast<const gchar *>(
                            g_ptr_array_index(entry->roms,
                                              dup->rom_index)));
                        const int slash = srcFile.lastIndexOf(QLatin1Char('/'));
                        if (slash >= 0)
                            srcFile = srcFile.mid(slash + 1);
                    }
                    QString existingPath = QString::fromUtf8(
                        dup->existing_rel_path != nullptr
                            ? dup->existing_rel_path : "");
                    if (dup->from_batch)
                        existingPath = tr("This import batch: %1")
                                           .arg(existingPath);
                    existingLines.append(
                        srcFile.isEmpty()
                            ? existingPath
                            : QStringLiteral("%1 → %2").arg(srcFile,
                                                            existingPath));
                    similarityLines.append(
                        dup->same_name
                            ? tr("Same name (%1%)").arg(dup->similarity)
                            : QStringLiteral("%1%").arg(dup->similarity));
                }
                if (set.kind == RH_DUP_SET_PARTIAL_MULTI_GAME &&
                    existingLines.isEmpty()) {
                    existingLines.append(tr("Multiple existing games"));
                }
                m_table->setItem(row, 0, new QTableWidgetItem(source));
                m_table->setItem(row, 1, new QTableWidgetItem(
                    existingLines.join(QLatin1Char('\n'))));
                m_table->setItem(row, 2, new QTableWidgetItem(
                    rh_ui::formatSize(dupSize)));
                m_table->setItem(row, 3, new QTableWidgetItem(
                    similarityLines.join(QLatin1Char('\n'))));

                auto *action = new QComboBox(m_table);
                action->addItem(tr("Skip"), static_cast<int>(RH_DUP_IGNORE));
                action->addItem(tr("Import as separate game"),
                                static_cast<int>(RH_DUP_SEPARATE));
                if (set.kind == RH_DUP_SET_ALL_SAME_GAME) {
                    action->addItem(tr("Merge into existing game"),
                                    static_cast<int>(RH_DUP_MERGE));
                    if (set.has_library_target) {
                        action->addItem(tr("Overwrite existing file"),
                                        static_cast<int>(RH_DUP_OVERWRITE));
                    }
                } else if (set.kind == RH_DUP_SET_PARTIAL_SAME_GAME) {
                    action->addItem(tr("Fill in existing game"),
                                    static_cast<int>(RH_DUP_FILL));
                }
                const int current = action->findData(
                    static_cast<int>(entry->dup_set_action));
                action->setCurrentIndex(current >= 0 ? current : 0);
                setActionWidget(row, action);

                m_rows.append(Row{entry, 0, true, action});
                rh_import_dup_set_clear(&set);
                continue;
            }

            for (guint j = 0; j < entry->dups->len; j++) {
                RhImportDup *dup = static_cast<RhImportDup *>(
                    g_ptr_array_index(entry->dups, j));
                const int row = m_table->rowCount();
                m_table->insertRow(row);

                QString source = entry->name != nullptr
                    ? QString::fromUtf8(entry->name) : QString();
                if (dup->rom_index < entry->roms->len) {
                    const char *file = static_cast<const char *>(
                        g_ptr_array_index(entry->roms, dup->rom_index));
                    source += QStringLiteral(" / ") + QString::fromUtf8(file);
                }

                QString existing = QString::fromUtf8(dup->existing_rel_path);
                if (dup->from_batch)
                    existing = tr("This import batch: %1").arg(existing);
                m_table->setItem(row, 0, new QTableWidgetItem(source));
                m_table->setItem(row, 1, new QTableWidgetItem(existing));
                m_table->setItem(row, 2, new QTableWidgetItem(
                    rh_ui::formatSize(dup->size)));
                m_table->setItem(row, 3, new QTableWidgetItem(
                    dup->same_name
                        ? tr("Same name (%1%)").arg(dup->similarity)
                        : QStringLiteral("%1%").arg(dup->similarity)));

                auto *action = new QComboBox(m_table);
                action->addItem(tr("Skip"), static_cast<int>(RH_DUP_IGNORE));
                action->addItem(tr("Import as separate game"),
                                static_cast<int>(RH_DUP_SEPARATE));
                action->addItem(tr("Merge into existing game"),
                                static_cast<int>(RH_DUP_MERGE));
                if (!dup->from_batch) {
                    action->addItem(tr("Overwrite existing file"),
                                    static_cast<int>(RH_DUP_OVERWRITE));
                }
                const int current = action->findData(
                    static_cast<int>(dup->action));
                action->setCurrentIndex(current >= 0 ? current : 0);
                setActionWidget(row, action);

                m_rows.append(Row{entry, dup->rom_index, false, action});
            }
        }
    }
    /* 顶部批量选项只列出当前至少有一行支持的处置，避免和行内下拉不一致。 */
    const RhDupAction bulkOrder[] = {
        RH_DUP_IGNORE, RH_DUP_SEPARATE, RH_DUP_MERGE,
        RH_DUP_OVERWRITE, RH_DUP_FILL
    };
    for (RhDupAction action : bulkOrder) {
        bool supported = false;
        for (const Row &row : m_rows) {
            if (row.action->findData(static_cast<int>(action)) >= 0) {
                supported = true;
                break;
            }
        }
        if (!supported)
            continue;
        QString label;
        switch (action) {
        case RH_DUP_IGNORE:
            label = tr("Skip");
            break;
        case RH_DUP_SEPARATE:
            label = tr("Import as separate game");
            break;
        case RH_DUP_MERGE:
            label = tr("Merge into existing game");
            break;
        case RH_DUP_OVERWRITE:
            label = tr("Overwrite existing file");
            break;
        case RH_DUP_FILL:
            label = tr("Fill in existing game");
            break;
        }
        bulk->addItem(label, static_cast<int>(action));
    }
    bulk->setEnabled(bulk->count() > 0);

    /* 列宽按内容决定；处置列还要容纳下拉框的完整宽度。 */
    rh_ui::centerTableItems(m_table);
    m_table->resizeColumnsToContents();
    int actionWidth = m_table->horizontalHeader()->sectionSizeHint(4);
    for (const Row &row : m_rows)
        actionWidth = qMax(actionWidth, row.action->sizeHint().width() + 20);
    if (m_table->columnWidth(4) < actionWidth)
        m_table->setColumnWidth(4, actionWidth);
    m_table->resizeRowsToContents();
    for (int r = 0; r < m_table->rowCount(); r++)
        m_table->setRowHeight(r, qMax(m_table->rowHeight(r), 34));
    rh_ui::fitDialogWidth(this, m_table, 900);

    connect(applyAll, &QPushButton::clicked, this, [this, bulk]() {
        const int value = bulk->currentData().toInt();
        for (const Row &row : m_rows) {
            const int index = row.action->findData(value);
            if (index >= 0)
                row.action->setCurrentIndex(index);
        }
    });

    auto *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    rh_ui::localizeStandardButtons(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(hint);
    layout->addLayout(bulkRow);
    layout->addWidget(m_table, 1);
    layout->addWidget(buttons);
}

void ImportDupsDialog::applyDecisions()
{
    for (const Row &row : m_rows) {
        const RhDupAction action =
            static_cast<RhDupAction>(row.action->currentData().toInt());
        if (row.multiSet)
            rh_import_entry_set_dup_action(row.entry, action);
        else
            rh_import_dup_set_action(row.entry, row.romIndex, action);
    }
}
