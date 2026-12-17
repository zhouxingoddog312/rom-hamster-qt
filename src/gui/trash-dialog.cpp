#include "trash-dialog.h"
#include "dialog-buttons.h"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "trash.h"

namespace {

QString formatSize(qint64 bytes)
{
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        unit++;
    }
    return QStringLiteral("%1 %2")
        .arg(value, 0, 'f', unit == 0 ? 0 : 1)
        .arg(QString::fromLatin1(units[unit]));
}

QString itemTitle(const RhTrashItem *item)
{
    if (g_strcmp0(item->kind, "game") == 0)
        return QString::fromUtf8(item->game_name != nullptr ? item->game_name : "");

    QString name = QString::fromUtf8(item->filename != nullptr ? item->filename : "");
    if (item->media_kind != nullptr)
        return QStringLiteral("[%1] %2").arg(QString::fromUtf8(item->media_kind), name);
    return name;
}

QString itemKindText(const RhTrashItem *item)
{
    if (g_strcmp0(item->kind, "game") == 0)
        return TrashDialog::tr("Game");
    if (item->media_kind != nullptr)
        return TrashDialog::tr("Media (%1)").arg(QString::fromUtf8(item->media_kind));
    return TrashDialog::tr("ROM");
}

QString itemLocation(const RhTrashItem *item)
{
    QString dir = QString::fromUtf8(item->dir_path != nullptr ? item->dir_path : "");
    if (item->filename != nullptr && item->filename[0] != '\0')
        return dir + QLatin1Char('/') + QString::fromUtf8(item->filename);
    return dir;
}

} // namespace

TrashDialog::TrashDialog(RhStore *store, const QString &root, QWidget *parent)
    : QDialog(parent), m_store(store), m_root(root)
{
    setWindowTitle(tr("Recycle Bin"));
    resize(860, 480);

    auto *layout = new QVBoxLayout(this);
    auto *hint = new QLabel(
        tr("Deleted games and files are kept inside the library until you restore "
           "or permanently remove them."),
        this);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels(
        {tr("Name"), tr("Platform"), tr("Type"), tr("Original Location"),
         tr("Deleted At"), tr("Size")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(m_table, 1);

    auto *buttons = new QDialogButtonBox(this);
    m_restore = buttons->addButton(tr("Restore"), QDialogButtonBox::ActionRole);
    m_purge = buttons->addButton(tr("Delete Permanently"), QDialogButtonBox::DestructiveRole);
    m_clear = buttons->addButton(tr("Empty Recycle Bin"), QDialogButtonBox::DestructiveRole);
    buttons->addButton(QDialogButtonBox::Close);
    rh_ui::localizeStandardButtons(buttons);
    layout->addWidget(buttons);

    connect(m_restore, &QPushButton::clicked, this, &TrashDialog::restoreSelected);
    connect(m_purge, &QPushButton::clicked, this, &TrashDialog::purgeSelected);
    connect(m_clear, &QPushButton::clicked, this, &TrashDialog::clearAll);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(m_table, &QTableWidget::itemSelectionChanged, this,
            &TrashDialog::updateButtons);
    connect(m_table, &QTableWidget::cellDoubleClicked, this,
            [this](int, int) { restoreSelected(); });

    reload();
}

void TrashDialog::reload()
{
    m_table->setRowCount(0);
    if (m_store == nullptr)
        return;

    RhErr err = RH_OK;
    GPtrArray *items = rh_trash_list(m_store, &err);
    if (items == nullptr)
        return;

    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Recycle Bin"),
            tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        g_ptr_array_unref(items);
        return;
    }

    m_table->setRowCount(static_cast<int>(items->len));
    for (guint i = 0; i < items->len; i++) {
        const auto *item = static_cast<const RhTrashItem *>(g_ptr_array_index(items, i));
        const int row = static_cast<int>(i);

        auto *nameItem = new QTableWidgetItem(itemTitle(item));
        nameItem->setData(Qt::UserRole,
                          QString::fromUtf8(item->id != nullptr ? item->id : ""));
        m_table->setItem(row, 0, nameItem);
        m_table->setItem(row, 1,
                         new QTableWidgetItem(QString::fromUtf8(
                             item->platform != nullptr ? item->platform : "")));
        m_table->setItem(row, 2, new QTableWidgetItem(itemKindText(item)));
        m_table->setItem(row, 3, new QTableWidgetItem(itemLocation(item)));
        m_table->setItem(row, 4,
                         new QTableWidgetItem(QString::fromUtf8(
                             item->deleted_at != nullptr ? item->deleted_at : "")));
        m_table->setItem(row, 5, new QTableWidgetItem(formatSize(item->size)));
    }
    g_ptr_array_unref(items);

    if (!m_columnsSized && m_table->rowCount() > 0) {
        m_table->resizeColumnsToContents();
        m_table->horizontalHeader()->setStretchLastSection(true);
        m_columnsSized = true;
    }
    updateButtons();
}

void TrashDialog::updateButtons()
{
    const bool hasSelection = !selectedId().isEmpty();
    if (m_restore != nullptr)
        m_restore->setEnabled(hasSelection);
    if (m_purge != nullptr)
        m_purge->setEnabled(hasSelection);
    if (m_clear != nullptr)
        m_clear->setEnabled(m_table->rowCount() > 0);
}

QString TrashDialog::selectedId() const
{
    const QList<QTableWidgetItem *> selected = m_table->selectedItems();
    if (selected.isEmpty())
        return QString();
    QTableWidgetItem *first = m_table->item(m_table->currentRow(), 0);
    return first != nullptr ? first->data(Qt::UserRole).toString() : QString();
}

void TrashDialog::restoreSelected()
{
    const QString id = selectedId();
    if (id.isEmpty())
        return;

    const QByteArray idUtf8 = id.toUtf8();
    const QByteArray rootUtf8 = m_root.toUtf8();
    gchar *message = nullptr;
    const RhErr err = rh_trash_restore(m_store, rootUtf8.constData(),
                                       idUtf8.constData(), &message);

    if (err == RH_ERR_EXISTS) {
        QMessageBox::warning(
            this, tr("Restore Failed"),
            tr("The original location already exists. Move or rename it first."));
        g_free(message);
        reload();
        return;
    }
    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Restore Failed"),
            tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        g_free(message);
        reload();
        return;
    }

    if (message != nullptr)
        QMessageBox::information(this, tr("Restored"),
                                 QString::fromUtf8(message));
    g_free(message);
    reload();
}

void TrashDialog::purgeSelected()
{
    const QString id = selectedId();
    if (id.isEmpty())
        return;

    if (QMessageBox::warning(
            this, tr("Delete Permanently"),
            tr("This item will be removed from disk and cannot be recovered. Continue?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
        return;

    const QByteArray idUtf8 = id.toUtf8();
    const QByteArray rootUtf8 = m_root.toUtf8();
    const RhErr err = rh_trash_purge(m_store, rootUtf8.constData(),
                                     idUtf8.constData());
    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Delete Failed"),
            tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
    }
    reload();
}

void TrashDialog::clearAll()
{
    if (m_table->rowCount() == 0)
        return;
    if (QMessageBox::warning(
            this, tr("Empty Recycle Bin"),
            tr("All %1 item(s) will be removed from disk and cannot be recovered. "
               "Continue?").arg(m_table->rowCount()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
        return;

    const QByteArray rootUtf8 = m_root.toUtf8();
    const RhErr err = rh_trash_clear(m_store, rootUtf8.constData());
    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Delete Failed"),
            tr("Some items could not be removed: %1")
                .arg(QString::fromUtf8(rh_err_str(err))));
    }
    reload();
}
