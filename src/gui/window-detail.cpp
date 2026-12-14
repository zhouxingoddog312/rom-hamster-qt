#include "window-detail.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRunnable>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QThreadPool>
#include <QUrl>
#include <QVBoxLayout>

#include "trash.h"

namespace {

QString formatBytes(qint64 bytes)
{
    if (bytes <= 0)
        return QString();
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        unit++;
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', unit == 0 ? 0 : 1)
        .arg(QString::fromLatin1(units[unit]));
}

bool isVideoFile(const QString &filename)
{
    const QString suffix = QFileInfo(filename).suffix().toLower();
    static const QStringList videoSuffixes = {"mp4", "avi", "mkv", "webm", "mov", "m4v"};
    return videoSuffixes.contains(suffix);
}

bool isImageFile(const QString &filename)
{
    const QString suffix = QFileInfo(filename).suffix().toLower();
    static const QStringList imageSuffixes = {"png", "jpg", "jpeg", "webp", "bmp", "gif"};
    return imageSuffixes.contains(suffix);
}

/*
 * 缩略图：缓存键 = 路径 + mtime + 目标尺寸，落在
 * QStandardPaths::CacheLocation/thumbs（§11）。
 */
class ThumbnailTask : public QObject, public QRunnable {
    Q_OBJECT
public:
    ThumbnailTask(QString path, QSize size)
        : m_path(std::move(path)), m_size(std::move(size))
    {
        setAutoDelete(true);
    }

    void run() override
    {
        QImage image;
        const QFileInfo info(m_path);
        const QString key = QStringLiteral("%1|%2|%3x%4")
                                .arg(m_path)
                                .arg(info.lastModified().toMSecsSinceEpoch())
                                .arg(m_size.width())
                                .arg(m_size.height());
        const QByteArray digest =
            QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Md5).toHex();

        const QString cacheDir =
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
            + QStringLiteral("/thumbs");
        const QString cachePath = cacheDir + QLatin1Char('/') + QString::fromLatin1(digest)
                                  + QStringLiteral(".png");

        if (QFileInfo::exists(cachePath) && image.load(cachePath)) {
            emit ready(m_path, image);
            return;
        }

        if (image.isNull()) {
            QImageReader reader(m_path);
            reader.setAutoTransform(true);
            const QSize original = reader.size();
            if (original.isValid()) {
                QSize scaled = original;
                scaled.scale(m_size, Qt::KeepAspectRatio);
                if (!scaled.isEmpty())
                    reader.setScaledSize(scaled);
            }
            image = reader.read();
            if (!image.isNull() && QDir().mkpath(cacheDir))
                image.save(cachePath, "PNG");
        }

        emit ready(m_path, image);
    }

signals:
    void ready(const QString &path, const QImage &image);

private:
    QString m_path;
    QSize   m_size;
};

} // namespace

DetailWindow::DetailWindow(RhStore *store, const QString &root, const QString &gameId,
                           QWidget *parent)
    : QDialog(parent), m_store(store), m_root(root), m_gameId(gameId)
{
    setWindowTitle(tr("Game Details"));
    resize(980, 760);
    m_layout = new QVBoxLayout(this);

    RhErr err = RH_OK;
    m_detail = rh_detail_load(store, gameId.toUtf8().constData(), FALSE, &err);
    if (m_detail == nullptr)
        m_loadError = QString::fromUtf8(rh_err_str(err));
    buildContent();
}

DetailWindow::~DetailWindow()
{
    if (m_detail != nullptr)
        rh_detail_free(m_detail);
}

void DetailWindow::buildContent()
{
    QLabel *title = new QLabel(this);
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() + 2.0);
    titleFont.setBold(true);
    title->setFont(titleFont);
    m_layout->addWidget(title);

    if (m_detail == nullptr) {
        title->setText(tr("Unable to Load Game Details"));
        m_layout->addWidget(new QLabel(tr("Error: %1").arg(m_loadError), this));
        return;
    }

    const RhGame *game = m_detail->game;
    title->setText(QString::fromUtf8(game->name != nullptr ? game->name : ""));
    m_dirPath = QString::fromUtf8(game->dir_path != nullptr ? game->dir_path : "");

    QGroupBox *meta = new QGroupBox(tr("Metadata"), this);
    QFormLayout *form = new QFormLayout(meta);
    auto addRow = [form](const QString &label, const QString &value) {
        if (value.isEmpty())
            return;
        form->addRow(label, new QLabel(value));
    };

    addRow(tr("Platform"), QString::fromUtf8(game->platform != nullptr ? game->platform : ""));
    addRow(tr("Developer"), QString::fromUtf8(game->developer != nullptr ? game->developer : ""));
    addRow(tr("Publisher"), QString::fromUtf8(game->publisher != nullptr ? game->publisher : ""));
    addRow(tr("Year"), game->year > 0 ? QString::number(game->year) : QString());
    addRow(tr("Genre"), QString::fromUtf8(game->genre != nullptr ? game->genre : ""));
    addRow(tr("Players"), game->players > 0 ? QString::number(game->players) : QString());
    addRow(tr("Region"), QString::fromUtf8(game->region != nullptr ? game->region : ""));
    addRow(tr("Rating"), game->rating > 0.0 ? QString::number(game->rating, 'f', 2) : QString());
    /* 旧记录可能没写入容器格式：按 ROM 文件名后缀补显示，避免一律 raw */
    QString romFormat = QString::fromUtf8(
        game->rom_format != nullptr ? game->rom_format : "");
    if ((romFormat.isEmpty() || romFormat == QLatin1String("raw"))
        && m_detail != nullptr && m_detail->roms != nullptr
        && m_detail->roms->len > 0) {
        const RhRomFile *first =
            static_cast<const RhRomFile *>(g_ptr_array_index(m_detail->roms, 0));
        const QString suffix =
            first->filename != nullptr
                ? QFileInfo(QString::fromUtf8(first->filename)).suffix().toLower()
                : QString();
        if (suffix == QLatin1String("zip") || suffix == QLatin1String("7z")
            || suffix == QLatin1String("chd") || suffix == QLatin1String("cso")
            || suffix == QLatin1String("wbfs") || suffix == QLatin1String("iso")
            || suffix == QLatin1String("rvz") || suffix == QLatin1String("gcz")
            || suffix == QLatin1String("ciso"))
            romFormat = suffix;
    }
    addRow(tr("ROM Format"), romFormat);
    /* rom_status 是 DAT 校验结论，直接显示 good/baddump/unknown 用户看不懂 */
    QString romStatus = QString::fromUtf8(game->rom_status != nullptr ? game->rom_status : "");
    if (romStatus == QLatin1String("good"))
        romStatus = tr("Verified against DAT");
    else if (romStatus == QLatin1String("baddump"))
        romStatus = tr("Known bad dump");
    else if (romStatus == QLatin1String("unknown"))
        romStatus = tr("Not verified");
    addRow(tr("DAT Verification"), romStatus);
    addRow(tr("DAT Source"), QString::fromUtf8(game->dat_source != nullptr ? game->dat_source : ""));
    addRow(tr("Patch Type"), QString::fromUtf8(game->patch_type != nullptr ? game->patch_type : ""));
    addRow(tr("Multi-disc"), game->is_multi_disc ? tr("Yes") : QString());
    addRow(tr("Arcade"), game->is_arcade ? tr("Yes") : QString());
    addRow(tr("Directory"), m_dirPath);
    addRow(tr("ROM Size"), formatBytes(m_detail->rom_bytes));
    addRow(tr("Media Size"), formatBytes(m_detail->media_bytes));
    m_layout->addWidget(meta);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(buildRomTab(), tr("ROM Files"));
    m_tabs->addTab(buildMediaTab(QStringLiteral("covers"), false), tr("Covers"));
    m_tabs->addTab(buildMediaTab(QStringLiteral("screenshots"), false), tr("Screenshots"));
    m_tabs->addTab(buildMediaTab(QStringLiteral("videos"), true), tr("Videos"));
    m_tabs->addTab(buildMediaTab(QStringLiteral("marquees"), false), tr("Marquees"));
    m_tabs->addTab(buildMediaTab(QStringLiteral("miximages"), false), tr("Composite Images"));
    m_tabs->addTab(buildDescriptionTab(), tr("Description"));
    m_tabs->addTab(buildMediaTab(QStringLiteral("patcher"), false), tr("Patches"));
    m_layout->addWidget(m_tabs, 1);
}

void DetailWindow::rebuild()
{
    if (m_detail != nullptr) {
        rh_detail_free(m_detail);
        m_detail = nullptr;
    }
    RhErr err = RH_OK;
    m_detail = rh_detail_load(m_store, m_gameId.toUtf8().constData(), FALSE, &err);
    if (m_detail == nullptr) {
        /* 最后一个文件被删除后游戏记录会被清理，此时关闭详情页。 */
        accept();
        return;
    }
    while (QLayoutItem *item = m_layout->takeAt(0)) {
        if (QWidget *widget = item->widget())
            widget->deleteLater();
        delete item;
    }
    m_tabs = nullptr;
    buildContent();
}

QString DetailWindow::filePath(const QString &filename) const
{
    return QDir(m_root).filePath(
        m_dirPath.isEmpty() ? filename : m_dirPath + QLatin1Char('/') + filename);
}

int DetailWindow::fileStatus(const QString &filename, qint64 expectedSize) const
{
    const QFileInfo info(filePath(filename));
    if (!info.exists() || !info.isFile())
        return 1;
    if (expectedSize >= 0 && info.size() != expectedSize)
        return 2;
    return 0;
}

QWidget *DetailWindow::buildRomTab()
{
    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);

    auto statusText = [this](int status) {
        if (status == 1)
            return tr("Missing (click to import)");
        if (status == 2)
            return tr("Size mismatch");
        return tr("OK");
    };

    QTableWidget *table = new QTableWidget(m_detail->roms->len, 7, page);
    table->setHorizontalHeaderLabels({tr("Filename"), tr("Size"), tr("Disc No."),
                                      QStringLiteral("CRC32"), QStringLiteral("MD5"),
                                      QStringLiteral("SHA1"), tr("File Status")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);

    for (guint i = 0; i < m_detail->roms->len; i++) {
        const RhRomFile *rom =
            static_cast<const RhRomFile *>(g_ptr_array_index(m_detail->roms, i));
        const int row = static_cast<int>(i);
        const QString filename =
            QString::fromUtf8(rom->filename != nullptr ? rom->filename : "");
        table->setItem(row, 0, new QTableWidgetItem(filename));
        table->setItem(row, 1, new QTableWidgetItem(
            rom->has_size ? formatBytes(rom->size) : QString()));
        table->setItem(row, 2, new QTableWidgetItem(
            rom->disc_no > 0 ? QString::number(rom->disc_no) : QString()));
        table->setItem(row, 3, new QTableWidgetItem(
            QString::fromUtf8(rom->crc32 != nullptr ? rom->crc32 : "")));
        table->setItem(row, 4, new QTableWidgetItem(
            QString::fromUtf8(rom->md5 != nullptr ? rom->md5 : "")));
        table->setItem(row, 5, new QTableWidgetItem(
            QString::fromUtf8(rom->sha1 != nullptr ? rom->sha1 : "")));
        table->setItem(row, 6, new QTableWidgetItem(
            statusText(fileStatus(filename, rom->has_size ? rom->size : -1))));
    }
    table->resizeColumnsToContents();
    layout->addWidget(table, 1);

    auto currentName = [table]() -> QString {
        const int row = table->currentRow();
        QTableWidgetItem *item = row >= 0 ? table->item(row, 0) : nullptr;
        return item != nullptr ? item->text() : QString();
    };

    QHBoxLayout *ops = new QHBoxLayout();
    QPushButton *install = new QPushButton(tr("Install / Replace"), page);
    QPushButton *rename = new QPushButton(tr("Rename"), page);
    QPushButton *remove = new QPushButton(tr("Delete File"), page);
    install->setToolTip(tr("Install a file for the selected entry when it is missing, "
                           "or replace the existing one; the old file goes to the recycle bin"));
    rename->setToolTip(tr("Rename the file on disk; the extension cannot be changed"));
    remove->setToolTip(tr("Move the file to the recycle bin and drop its record"));
    ops->addStretch(1);
    ops->addWidget(install);
    ops->addWidget(rename);
    ops->addWidget(remove);
    layout->addLayout(ops);

    connect(install, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            installFile(QString(), name, QFileInfo::exists(filePath(name)));
    });
    connect(rename, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            renameFile(QString(), name);
    });
    connect(remove, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            removeFile(QString(), name);
    });
    connect(table, &QTableWidget::cellClicked, this, [this, table](int row, int column) {
        if (column != 6)
            return;
        QTableWidgetItem *item = table->item(row, 0);
        if (item != nullptr && fileStatus(item->text(), -1) == 1)
            installFile(QString(), item->text(), false);
    });
    return page;
}

QWidget *DetailWindow::buildMediaTab(const QString &kind, bool externalPlayer)
{
    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);

    auto statusText = [this](int status) {
        if (status == 1)
            return tr("Missing");
        if (status == 2)
            return tr("Size mismatch");
        return QString();
    };

    /* 补丁（.ips/.bps/.pkg…）不是图片，给预览区只会显示“非图片文件”，
     * 白白占掉半页；这个分页只留列表与操作按钮。 */
    const bool withPreview = kind != QStringLiteral("patcher");

    QSplitter *splitter = new QSplitter(Qt::Vertical, page);
    QListWidget *list = new QListWidget(splitter);
    QLabel *preview = nullptr;
    if (withPreview) {
        preview = new QLabel(splitter);
        preview->setAlignment(Qt::AlignCenter);
        preview->setMinimumHeight(220);
        preview->setText(tr("Select a file to preview"));
        preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    }
    splitter->addWidget(list);
    if (preview != nullptr) {
        splitter->addWidget(preview);
        splitter->setStretchFactor(1, 1);
    }
    layout->addWidget(splitter, 1);

    for (guint i = 0; i < m_detail->media->len; i++) {
        const RhMediaFile *media =
            static_cast<const RhMediaFile *>(g_ptr_array_index(m_detail->media, i));
        if (g_strcmp0(media->kind, kind.toUtf8().constData()) != 0)
            continue;
        const QString filename =
            QString::fromUtf8(media->filename != nullptr ? media->filename : "");
        const int status = fileStatus(filename, media->has_size ? media->size : -1);
        const QString statusLabel = statusText(status);
        QListWidgetItem *item = new QListWidgetItem(
            statusLabel.isEmpty() ? filename
                                  : QStringLiteral("%1 [%2]").arg(filename, statusLabel),
            list);
        item->setData(Qt::UserRole, filename);
        item->setToolTip(filename);
    }

    QPushButton *open = new QPushButton(
        externalPlayer ? tr("Open with External Player") : tr("Open with System Application"),
        page);
    open->setEnabled(false);

    QHBoxLayout *ops = new QHBoxLayout();
    QPushButton *install = new QPushButton(tr("Install / Replace"), page);
    QPushButton *rename = new QPushButton(tr("Rename"), page);
    QPushButton *remove = new QPushButton(tr("Delete File"), page);
    install->setToolTip(tr("Install a file for the selected entry when it is missing, "
                           "or replace the existing one; the old file goes to the recycle bin"));
    rename->setToolTip(tr("Rename the file on disk; the extension cannot be changed"));
    remove->setToolTip(tr("Move the file to the recycle bin and drop its record"));
    ops->addWidget(open);
    ops->addStretch(1);
    ops->addWidget(install);
    ops->addWidget(rename);
    ops->addWidget(remove);
    layout->addLayout(ops);

    auto itemName = [](QListWidgetItem *item) -> QString {
        return item != nullptr ? item->data(Qt::UserRole).toString() : QString();
    };
    auto currentName = [list, itemName]() -> QString {
        return itemName(list->currentItem());
    };

    QObject::connect(list, &QListWidget::currentItemChanged, this,
                     [this, preview, open, itemName](QListWidgetItem *current,
                                                     QListWidgetItem *) {
                         const QString filename = itemName(current);
                         open->setEnabled(!filename.isEmpty());
                         if (filename.isEmpty() || preview == nullptr)
                             return;
                         const QString path = filePath(filename);
                         if (isVideoFile(filename) || !isImageFile(filename)) {
                             preview->setPixmap(QPixmap());
                             preview->setText(tr("Not an image file: %1").arg(path));
                             return;
                         }
                         preview->setText(tr("Loading…"));
                         ThumbnailTask *task =
                             new ThumbnailTask(path, QSize(720, 480));
                         QObject::connect(task, &ThumbnailTask::ready, this,
                                          [this, preview, path](const QString &loaded,
                                                                const QImage &image) {
                                              if (loaded != path)
                                                  return;
                                              if (image.isNull()) {
                                                  preview->setText(
                                                      tr("Unable to decode: %1").arg(path));
                                                  return;
                                              }
                                              preview->setPixmap(QPixmap::fromImage(image));
                                          });
                         QThreadPool::globalInstance()->start(task);
                     });

    QObject::connect(list, &QListWidget::itemDoubleClicked, this,
                     [this, kind, itemName](QListWidgetItem *item) {
                         const QString filename = itemName(item);
                         if (!filename.isEmpty() && fileStatus(filename, -1) == 1)
                             installFile(kind, filename, false);
                     });

    QObject::connect(open, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(filePath(filename)));
    });
    QObject::connect(install, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            installFile(kind, filename, QFileInfo::exists(filePath(filename)));
    });
    QObject::connect(rename, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            renameFile(kind, filename);
    });
    QObject::connect(remove, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            removeFile(kind, filename);
    });

    return page;
}

QWidget *DetailWindow::buildDescriptionTab()
{
    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);

    QPlainTextEdit *text = new QPlainTextEdit(page);
    text->setReadOnly(true);
    const gchar *description = m_detail->game->description;
    text->setPlainText(description != nullptr && *description != '\0'
                           ? QString::fromUtf8(description)
                           : tr("(No description)"));
    layout->addWidget(text, 1);

    QStringList introFiles;
    for (guint i = 0; i < m_detail->media->len; i++) {
        const RhMediaFile *media =
            static_cast<const RhMediaFile *>(g_ptr_array_index(m_detail->media, i));
        if (g_strcmp0(media->kind, "intro") == 0 && media->filename != nullptr)
            introFiles.append(QString::fromUtf8(media->filename));
    }
    if (!introFiles.isEmpty()) {
        QListWidget *list = new QListWidget(page);
        list->addItems(introFiles);
        QObject::connect(list, &QListWidget::itemDoubleClicked, this,
                         [this](QListWidgetItem *item) {
                             if (item != nullptr)
                                 QDesktopServices::openUrl(
                                     QUrl::fromLocalFile(filePath(item->text())));
                         });
        layout->addWidget(list);
    }

    return page;
}

void DetailWindow::installFile(const QString &kind, const QString &filename, bool replace)
{
    const QString target = filePath(filename);
    const QString suffix = QFileInfo(filename).suffix();
    const QString source = QFileDialog::getOpenFileName(
        this, replace ? tr("Replace File") : tr("Import Missing File"), QString(),
        tr("Expected file type (*.%1)").arg(suffix));
    if (source.isEmpty())
        return;

    if (replace && QFileInfo::exists(target)) {
        if (QMessageBox::question(
                this, tr("Replace File"),
                tr("The existing file will be moved to the library's recycle bin:\n%1")
                    .arg(target),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            != QMessageBox::Yes)
            return;
        const QByteArray root = m_root.toUtf8();
        const QByteArray dirPath = m_dirPath.toUtf8();
        const QByteArray name = filename.toUtf8();
        const QByteArray kindUtf8 = kind.toUtf8();
        const RhErr trashErr = rh_trash_discard_file(
            m_store, root.constData(), dirPath.constData(), name.constData(),
            kind.isEmpty() ? nullptr : kindUtf8.constData());
        if (trashErr != RH_OK) {
            QMessageBox::warning(
                this, tr("Replace Failed"),
                tr("Unable to move the old file to the library's recycle bin: %1")
                    .arg(QString::fromUtf8(rh_err_str(trashErr))));
            return;
        }
    }

    QGuiApplication::setOverrideCursor(Qt::WaitCursor);
    const QByteArray root = m_root.toUtf8();
    const QByteArray id = m_gameId.toUtf8();
    const QByteArray name = filename.toUtf8();
    const QByteArray src = QDir::toNativeSeparators(source).toUtf8();
    const QByteArray kindUtf8 = kind.toUtf8();
    RhManageFileResult result = {};
    const RhErr err = rh_manage_install_file(
        m_store, root.constData(), id.constData(),
        kind.isEmpty() ? nullptr : kindUtf8.constData(), name.constData(),
        src.constData(), replace ? TRUE : FALSE, &result);
    QGuiApplication::restoreOverrideCursor();

    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Import Failed"),
            tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    const bool hashChanged = result.hash_changed;
    rh_manage_file_result_clear(&result);
    if (hashChanged) {
        QMessageBox::information(
            this, tr("File Imported"),
            tr("The new file's hash differs from the previous record; "
               "size and hashes have been updated."));
    }
    rebuild();
}

void DetailWindow::renameFile(const QString &kind, const QString &filename)
{
    const QString oldBase = QFileInfo(filename).fileName();
    bool ok = false;
    const QString newName =
        QInputDialog::getText(this, tr("Rename File"),
                              tr("New filename (the extension must stay the same):"),
                              QLineEdit::Normal, oldBase, &ok)
            .trimmed();
    if (!ok || newName.isEmpty() || newName == oldBase)
        return;

    const QByteArray root = m_root.toUtf8();
    const QByteArray id = m_gameId.toUtf8();
    const QByteArray oldName = filename.toUtf8();
    const QByteArray newNameUtf8 = newName.toUtf8();
    const QByteArray kindUtf8 = kind.toUtf8();
    const RhErr err = rh_manage_rename_file(
        m_store, root.constData(), id.constData(),
        kind.isEmpty() ? nullptr : kindUtf8.constData(), oldName.constData(),
        newNameUtf8.constData());

    if (err == RH_ERR_EXISTS) {
        QMessageBox::warning(this, tr("Rename Failed"),
                             tr("A file with that name already exists."));
        return;
    }
    if (err == RH_ERR_INVALID) {
        QMessageBox::warning(this, tr("Rename Failed"),
                             tr("Invalid name, or the extension differs from the original."));
        return;
    }
    if (err != RH_OK) {
        QMessageBox::warning(this, tr("Rename Failed"),
                             tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    rebuild();
}

void DetailWindow::removeFile(const QString &kind, const QString &filename)
{
    /* 文件已被手动删掉时，回收库里没有东西可还原，提示必须说清楚只是
     * 移除记录，否则“移入回收库”会误导用户。 */
    const QString fullPath =
        QDir(m_root).filePath(QDir(m_dirPath).filePath(filename));
    const QString question = QFileInfo::exists(fullPath)
        ? tr("%1 will be moved to the library's recycle bin and removed from the library. You can restore it from Manage Games ▸ Recycle Bin.")
              .arg(filename)
        : tr("%1 is no longer on disk; this only removes its record from the library.")
              .arg(filename);
    if (QMessageBox::question(this, tr("Delete File"), question,
                              QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No)
        != QMessageBox::Yes)
        return;

    const QByteArray root = m_root.toUtf8();
    const QByteArray dirPath = m_dirPath.toUtf8();
    const QByteArray name = filename.toUtf8();
    const QByteArray kindUtf8 = kind.toUtf8();
    const RhErr err = rh_trash_file(
        m_store, root.constData(), dirPath.constData(), name.constData(),
        kind.isEmpty() ? nullptr : kindUtf8.constData(), nullptr);
    if (err != RH_OK) {
        QMessageBox::warning(this, tr("Delete Failed"),
                             tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    rebuild();
}

#include "window-detail.moc"
