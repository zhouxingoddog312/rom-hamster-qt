#include "window-detail.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QEvent>
#include <QFile>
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
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPolygon>
#include <QPushButton>
#include <QRunnable>
#include <QSettings>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QThreadPool>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#ifdef RH_MULTIMEDIA
#include <QAudioOutput>
#include <QMediaPlayer>
#include <QSlider>
#include <QStackedWidget>
#include <QVideoWidget>
#endif

#ifdef Q_OS_WIN
#include <windows.h>
#include <shobjidl.h>
#endif

#include "table-utils.h"
#include "trash.h"

namespace {

#ifdef Q_OS_WIN
/* 没有 Qt Multimedia 时，向 Windows 外壳要视频首帧缩略图，让视频在预览
 * 框里也能看到画面（静止帧，不内嵌播放）。 */
QImage shellThumbnail(const QString &path, int edge)
{
    QImage image;
    IShellItemImageFactory *factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(
            reinterpret_cast<LPCWSTR>(path.utf16()), nullptr,
            IID_PPV_ARGS(&factory))))
        return image;
    SIZE size;
    size.cx = edge;
    size.cy = edge;
    HBITMAP bitmap = nullptr;
    if (SUCCEEDED(factory->GetImage(size, SIIGBF_RESIZETOFIT, &bitmap))
        && bitmap != nullptr) {
        image = QImage::fromHBITMAP(bitmap);
        DeleteObject(bitmap);
    }
    factory->Release();
    return image;
}
#endif

QString formatDuration(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 total = ms / 1000;
    return QStringLiteral("%1:%2")
        .arg(total / 60, 2, 10, QLatin1Char('0'))
        .arg(total % 60, 2, 10, QLatin1Char('0'));
}

QString formatBytes(qint64 bytes)
{
    return rh_ui::formatSize(bytes);
}

/* 喇叭图标：用 QPainter 画，避免依赖平台主题图标（Windows 上 fromTheme 常为空）。
 * muted=true 时加一道斜杠。 */
QIcon speakerIcon(bool muted)
{
    QPixmap pix(20, 20);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor color = QGuiApplication::palette().color(QPalette::WindowText);
    painter.setPen(QPen(color, 1.4));
    painter.setBrush(color);
    QPolygon cone;
    cone << QPoint(3, 8) << QPoint(6, 8) << QPoint(10, 4) << QPoint(10, 16)
         << QPoint(6, 12) << QPoint(3, 12);
    painter.drawPolygon(cone);
    painter.setBrush(Qt::NoBrush);
    if (muted) {
        painter.drawLine(QPointF(12.5, 7.0), QPointF(17.5, 13.0));
        painter.drawLine(QPointF(17.5, 7.0), QPointF(12.5, 13.0));
    } else {
        painter.drawArc(QRectF(8.5, 6.0, 5.0, 8.0), -60 * 16, 120 * 16);
        painter.drawArc(QRectF(7.0, 3.0, 9.0, 14.0), -60 * 16, 120 * 16);
    }
    painter.end();
    return QIcon(pix);
}

/* 补入/替换的默认类型过滤：按当前分页（和 ROM 页的平台）限定后缀。
 * ROM 与补丁分页保留「所有文件」兜底；图片/视频/说明分页只给该类型的后缀，
 * 不允许塞进别类文件。后缀一律取自 platforms.conf（[media_suffix_rules]、
 * 各平台的 ROM/补丁后缀），与导入判定共用同一张表，不再在 GUI 里另写一份。 */
QString fileTypeFilters(const QString &kind, const RhPlatformRules *rules,
                        const char *platformId)
{
    const QString all = QObject::tr("All Files") + QStringLiteral(" (*)");
    QStringList patterns;
    auto append = [&patterns](const GPtrArray *list) {
        for (guint i = 0; list != nullptr && i < list->len; i++) {
            const QString pattern = QStringLiteral("*%1").arg(QString::fromUtf8(
                static_cast<const char *>(g_ptr_array_index(list, i))));
            if (!patterns.contains(pattern))
                patterns << pattern;
        }
    };

    if (kind.isEmpty()) {
        const RhPlatform *platform = (rules != nullptr && platformId != nullptr)
            ? rh_platform_by_id(rules, platformId)
            : nullptr;
        if (platform != nullptr)
            append(platform->suffixes);
        if (patterns.isEmpty())
            return all;
        return QObject::tr("Platform ROM files") + QStringLiteral(" (")
               + patterns.join(QLatin1Char(' ')) + QStringLiteral(");;") + all;
    }

    if (kind == QStringLiteral("patcher")) {
        /* 通用补丁后缀 + 各平台 patch_formats（.pkg/.cia/.3dsx 等都在这里）。 */
        if (rules != nullptr) {
            append(rh_platform_media_suffixes(rules, "patcher_generic"));
            const GPtrArray *platforms = rh_platform_all(rules);
            for (guint i = 0; i < platforms->len; i++) {
                const RhPlatform *platform =
                    static_cast<const RhPlatform *>(g_ptr_array_index(platforms, i));
                append(platform->patch_formats);
            }
        }
        if (patterns.isEmpty())
            return all;
        return QObject::tr("Patches") + QStringLiteral(" (")
               + patterns.join(QLatin1Char(' ')) + QStringLiteral(");;") + all;
    }

    append(rh_platform_media_suffixes(rules, kind.toUtf8().constData()));
    if (patterns.isEmpty())
        return all;

    const char *label = "Files";
    if (kind == QStringLiteral("videos"))
        label = "Videos";
    else if (kind == QStringLiteral("intro"))
        label = "Text files";
    else
        label = "Images";
    return QObject::tr(label) + QStringLiteral(" (")
           + patterns.join(QLatin1Char(' ')) + QStringLiteral(")");
}

/* 分页首次显示时把文件列表压到「表头 + 4 行」的高度，其余留给预览；
 * 之后用户拖动分隔条即按用户的比例，不再自动重置。 */
class SplitterDefaultSizer : public QObject {
public:
    SplitterDefaultSizer(QSplitter *splitter, QTableWidget *table)
        : QObject(splitter), m_splitter(splitter), m_table(table)
    {
    }

    /* 窗口已经显示（详情页重建）时不会再有 Show 事件，补一次延迟执行。 */
    void schedule()
    {
        QTimer::singleShot(0, this, [this]() {
            if (!m_applied)
                apply();
        });
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (!m_applied && watched == m_splitter
            && (event->type() == QEvent::Show || event->type() == QEvent::Resize))
            apply();
        return QObject::eventFilter(watched, event);
    }

private:
    void apply()
    {
        const int available = m_splitter->height();
        if (available < 120)
            return;
        int header = m_table->horizontalHeader()->sizeHint().height();
        if (header <= 0)
            header = 26;
        int height = header + 4 * m_table->verticalHeader()->defaultSectionSize()
                     + 2 * m_table->frameWidth();
        height = qBound(80, height, available / 2);
        m_applied = true;
        m_splitter->setSizes({height, available - height});
    }

    QSplitter *m_splitter;
    QTableWidget *m_table;
    bool m_applied = false;
};

void setListRowHeights(QSplitter *splitter, QTableWidget *table)
{
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    auto *sizer = new SplitterDefaultSizer(splitter, table);
    splitter->installEventFilter(sizer);
    sizer->schedule();
}


/* 表格列宽：按当前内容自适应但设上限（超长内容省略显示，不撑大窗口），
 * 前几列至少 60px，最后一列拉伸填满；表头与单元格统一居中。 */
void setupTableColumns(QTableWidget *table, const QString &settingsKey)
{
    Q_UNUSED(settingsKey);
    const int columns = table->columnCount();
    if (columns <= 0)
        return;
    QHeaderView *header = table->horizontalHeader();
    header->setStretchLastSection(true);
    rh_ui::applyTableLayout(table, 360);
    for (int c = 0; c < columns - 1; c++) {
        if (table->columnWidth(c) < 60)
            table->setColumnWidth(c, 60);
    }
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

DetailWindow::DetailWindow(RhStore *store, const RhPlatformRules *rules,
                           const QString &root, const QString &gameId,
                           QWidget *parent)
    : QDialog(parent), m_store(store), m_rules(rules), m_root(root), m_gameId(gameId)
{
    setWindowTitle(tr("Game Details"));
    resize(980, 760);
    m_layout = new QVBoxLayout(this);

    RhErr err = RH_OK;
    m_detail = rh_detail_load(store, gameId.toUtf8().constData(), FALSE, &err);
    if (m_detail == nullptr)
        m_loadError = QString::fromUtf8(rh_err_str(err));
    buildContent();
    m_signature = stateSignature();
}

/* 页面可能因外部操作变化（例如回收库还原了文件/记录）：窗口重新激活时
 * 比对指纹，有变化才重建，避免盖掉用户的选择与预览。 */
bool DetailWindow::event(QEvent *event)
{
    const bool handled = QDialog::event(event);
    if (event->type() == QEvent::WindowActivate && m_store != nullptr
        && m_detail != nullptr) {
        const QString signature = stateSignature();
        if (signature != m_signature)
            rebuild();
    }
    return handled;
}

QString DetailWindow::stateSignature() const
{
    if (m_detail == nullptr)
        return QString();
    QStringList parts;
    parts << QString::number(m_detail->roms != nullptr ? m_detail->roms->len : 0)
          << QString::number(m_detail->media != nullptr ? m_detail->media->len : 0);
    if (m_detail->roms != nullptr) {
        for (guint i = 0; i < m_detail->roms->len; i++) {
            const RhRomFile *rom =
                static_cast<const RhRomFile *>(g_ptr_array_index(m_detail->roms, i));
            const QString filename =
                QString::fromUtf8(rom->filename != nullptr ? rom->filename : "");
            const QFileInfo info(filePath(filename));
            parts << QStringLiteral("r|%1|%2|%3")
                         .arg(filename)
                         .arg(info.exists() ? 1 : 0)
                         .arg(info.exists() ? info.size() : -1);
        }
    }
    if (m_detail->media != nullptr) {
        for (guint i = 0; i < m_detail->media->len; i++) {
            const RhMediaFile *media =
                static_cast<const RhMediaFile *>(g_ptr_array_index(m_detail->media, i));
            const QString filename =
                QString::fromUtf8(media->filename != nullptr ? media->filename : "");
            const QFileInfo info(filePath(filename));
            parts << QStringLiteral("m|%1|%2|%3|%4")
                         .arg(QString::fromUtf8(media->kind != nullptr ? media->kind : ""),
                              filename)
                         .arg(info.exists() ? 1 : 0)
                         .arg(info.exists() ? info.size() : -1);
        }
    }
    return parts.join(QLatin1Char('\n'));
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

    /* 标题行右侧放「打开游戏目录」：直接跳到库内该游戏的文件夹。 */
    QPushButton *openDir = new QPushButton(tr("Open Game Folder"), this);
    openDir->setAutoDefault(false);
    openDir->setToolTip(tr("Open this game's folder in the file manager"));
    auto *titleRow = new QHBoxLayout();
    titleRow->addWidget(title, 1);
    titleRow->addWidget(openDir);
    m_layout->addLayout(titleRow);

    if (m_detail == nullptr) {
        title->setText(tr("Unable to Load Game Details"));
        openDir->setEnabled(false);
        m_layout->addWidget(new QLabel(tr("Error: %1").arg(m_loadError), this));
        return;
    }

    const RhGame *game = m_detail->game;
    title->setText(QString::fromUtf8(game->name != nullptr ? game->name : ""));
    m_dirPath = QString::fromUtf8(game->dir_path != nullptr ? game->dir_path : "");
    QObject::connect(openDir, &QPushButton::clicked, this, [this]() {
        const QString dir = QDir(m_root).filePath(m_dirPath);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });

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
    /* 没有任何 ROM 行时 rom_format 的默认值 raw 没有意义，显示“未知”；
     * 有 ROM 后按容器后缀/真实格式显示。 */
    QString romFormat;
    if (m_detail != nullptr && m_detail->roms != nullptr
        && m_detail->roms->len > 0) {
        romFormat = QString::fromUtf8(
            game->rom_format != nullptr ? game->rom_format : "");
        if (romFormat.isEmpty() || romFormat == QLatin1String("raw")) {
            const RhRomFile *first = static_cast<const RhRomFile *>(
                g_ptr_array_index(m_detail->roms, 0));
            const QString suffix =
                first->filename != nullptr
                    ? QFileInfo(QString::fromUtf8(first->filename)).suffix().toLower()
                    : QString();
            if (suffix == QLatin1String("zip") || suffix == QLatin1String("7z")
                || suffix == QLatin1String("chd") || suffix == QLatin1String("cso")
                || suffix == QLatin1String("wbfs") || suffix == QLatin1String("iso")
                || suffix == QLatin1String("rvz") || suffix == QLatin1String("gcz")
                || suffix == QLatin1String("ciso") || suffix == QLatin1String("3ds")
                || suffix == QLatin1String("3dz") || suffix == QLatin1String("cci")
                || suffix == QLatin1String("cxi"))
                romFormat = suffix;
            else if (romFormat.isEmpty())
                romFormat = QStringLiteral("raw");
        }
    } else {
        romFormat = tr("Unknown");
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
    /* 第 14 批验收：元数据页不再显示「DAT 来源」行——来源平台对用户没有意义，
     * 来源信息仍可在 DAT Sources 对话框与 CLI dat detail 中查看。 */
    addRow(tr("Patch Type"), QString::fromUtf8(game->patch_type != nullptr ? game->patch_type : ""));
    addRow(tr("Multi-disc"), game->is_multi_disc ? tr("Yes") : QString());
    addRow(tr("Arcade"), game->is_arcade ? tr("Yes") : QString());
    addRow(tr("Directory"), m_dirPath);
    addRow(tr("ROM Size"), formatBytes(m_detail->rom_bytes));
    /* 整个游戏目录（含 ROM 与所有媒体/散落文件）的实际占用。 */
    qint64 dirBytes = 0;
    {
        const QString gameDir = QDir(m_root).filePath(m_dirPath);
        QDirIterator it(gameDir, QDir::Files | QDir::Hidden,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            dirBytes += it.fileInfo().size();
        }
    }
    addRow(tr("Directory Size"), formatBytes(dirBytes));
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
    /* 删除/补入单个文件后重建整个页面，但用户所在的分页要保持不变：
     * 在封面页删掉一张、还剩其它封面时，不该跳回第一个“ROM 文件”页。 */
    const int currentTab = m_tabs != nullptr ? m_tabs->currentIndex() : 0;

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
#ifdef RH_MULTIMEDIA
    /* 旧分页（含播放器）已排入删除队列，先丢掉指向它们的指针。 */
    m_videoPlayer = nullptr;
    m_videoStack = nullptr;
    m_videoOut = nullptr;
    m_videoTransport = nullptr;
#endif
    buildContent();
    if (m_tabs != nullptr && currentTab >= 0 && currentTab < m_tabs->count())
        m_tabs->setCurrentIndex(currentTab);
    m_signature = stateSignature();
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
    setupTableColumns(table, QStringLiteral("tableColumns/detail/rom"));
    rh_ui::enableBlankClickClear(table);
    layout->addWidget(table, 1);

    auto currentName = [table]() -> QString {
        const int row = table->currentRow();
        QTableWidgetItem *item = row >= 0 ? table->item(row, 0) : nullptr;
        return item != nullptr ? item->text() : QString();
    };

    QHBoxLayout *ops = new QHBoxLayout();
    QPushButton *install = new QPushButton(tr("Install"), page);
    QPushButton *replace = new QPushButton(tr("Replace"), page);
    install->setEnabled(false);
    replace->setEnabled(false);
    QPushButton *rename = new QPushButton(tr("Rename"), page);
    QPushButton *park = new QPushButton(tr("Move File to Recycle Bin"), page);
    QPushButton *remove = new QPushButton(tr("Delete This Record (and File)"), page);
    install->setToolTip(tr("Fill a missing entry with a file, or — with no row selected — "
                           "add a new file of this page's type."));
    replace->setToolTip(tr("Replace the selected existing file; the old file goes to "
                           "the recycle bin."));
    rename->setToolTip(tr("Rename the file on disk; changing the extension asks for "
                          "confirmation first"));
    park->setToolTip(tr("Move the file to the recycle bin but keep its record; the row "
                        "stays and the status becomes Missing. Restore from the recycle "
                        "bin or use Install later."));
    remove->setToolTip(tr("Move the file to the recycle bin and delete its record (the "
                          "row disappears). Also works on a Missing entry — it just "
                          "drops the record."));
    ops->addStretch(1);
    ops->addWidget(install);
    ops->addWidget(replace);
    ops->addWidget(rename);
    ops->addWidget(park);
    ops->addWidget(remove);
    layout->addLayout(ops);

    connect(install, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (name.isEmpty())
            addFile(QString());
        else
            installFile(QString(), name, false);
    });
    connect(replace, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            installFile(QString(), name, true);
    });
    connect(rename, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            renameFile(QString(), name);
    });
    connect(park, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            parkFile(QString(), name);
    });
    connect(remove, &QPushButton::clicked, this, [this, currentName]() {
        const QString name = currentName();
        if (!name.isEmpty())
            removeFile(QString(), name);
    });
    /* A 只在文件确实在磁盘上时有意义；缺失/未选中时禁用，B 始终可用。 */
    auto updateParkEnabled = [this, park, currentName]() {
        const QString name = currentName();
        park->setEnabled(!name.isEmpty() && fileStatus(name, -1) != 1);
    };
    /* 补入负责“缺文件”：选中缺失行补到该条；未选中任何行时表示该分页这一
     * 类型还没有文件，追加一条新记录。替换只负责已有的文件。 */
    auto updateInstallState = [this, install, replace, currentName]() {
        const QString name = currentName();
        const bool missing = !name.isEmpty() && fileStatus(name, -1) == 1;
        install->setEnabled(name.isEmpty() || missing);
        replace->setEnabled(!name.isEmpty() && !missing);
    };
    /* 点击表格空白处会清空当前行：currentCellChanged 与 itemSelectionChanged
     * 都要刷新按钮状态，否则「补入」会停在禁用。 */
    auto syncButtons = [updateParkEnabled, updateInstallState]() {
        updateParkEnabled();
        updateInstallState();
    };
    connect(table, &QTableWidget::itemSelectionChanged, this, syncButtons);
    connect(table, &QTableWidget::currentCellChanged, this,
            [syncButtons](int, int, int, int) { syncButtons(); });
    updateParkEnabled();
    updateInstallState();
    connect(table, &QTableWidget::cellClicked, this, [this, table](int row, int column) {
        if (column != 6)
            return;
        QTableWidgetItem *item = table->item(row, 0);
        if (item != nullptr && fileStatus(item->text(), -1) == 1)
            installFile(QString(), item->text(), false);
    });
    /* 默认优先选中第一个缺失的文件，打开分页即可直接点“补入”。 */
    for (int r = 0; r < table->rowCount(); r++) {
        QTableWidgetItem *item = table->item(r, 0);
        if (item != nullptr && fileStatus(item->text(), -1) == 1) {
            table->selectRow(r);
            break;
        }
    }
    if (table->currentRow() < 0 && table->rowCount() > 0)
        table->selectRow(0);
    updateParkEnabled();
    updateInstallState();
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
        return tr("OK");
    };

    /* 补丁（.ips/.bps/.pkg…）不是图片，给预览区只会显示“非图片文件”，
     * 白白占掉半页；这个分页只留列表与操作按钮。 */
    const bool withPreview = kind != QStringLiteral("patcher");

    QSplitter *splitter = new QSplitter(Qt::Vertical, page);
    QTableWidget *table = new QTableWidget(splitter);
    splitter->addWidget(table);
    QLabel *preview = nullptr;
    /* 有 Qt Multimedia 时，视频分页的预览区换成“图片/文本标签 + 播放器”的
     * 堆叠页：选中视频就地播放，避免每次都弹外部播放器。 */
#ifdef RH_MULTIMEDIA
    QStackedWidget *previewStack = nullptr;
    QVideoWidget *videoOut = nullptr;
    QMediaPlayer *videoPlayer = nullptr;
    QPushButton *playPause = nullptr;
    QWidget *transport = nullptr;
    QSlider *positionSlider = nullptr;
    QLabel *timeLabel = nullptr;
#endif
    if (withPreview) {
        QWidget *previewHost = new QWidget(splitter);
        auto *hostLayout = new QVBoxLayout(previewHost);
        hostLayout->setContentsMargins(0, 0, 0, 0);
        hostLayout->setSpacing(4);

        preview = new QLabel(previewHost);
        preview->setAlignment(Qt::AlignCenter);
        preview->setMinimumHeight(220);
        preview->setText(tr("Select a file to preview"));
        preview->setTextInteractionFlags(Qt::TextSelectableByMouse);

        bool videoCapable = false;
#ifdef RH_MULTIMEDIA
        videoCapable = kind == QStringLiteral("videos");
        if (videoCapable) {
            videoOut = new QVideoWidget(previewHost);
            videoOut->setMinimumHeight(220);
            previewStack = new QStackedWidget(previewHost);
            previewStack->addWidget(preview);
            previewStack->addWidget(videoOut);
            previewStack->setCurrentWidget(preview);
            hostLayout->addWidget(previewStack, 1);

            transport = new QWidget(previewHost);
            auto *transportLayout = new QHBoxLayout(transport);
            transportLayout->setContentsMargins(0, 0, 0, 0);
            playPause = new QPushButton(transport);
            playPause->setAutoDefault(false);
            playPause->setIcon(style()->standardIcon(QStyle::SP_MediaPlay));
            playPause->setToolTip(tr("Play"));
            positionSlider = new QSlider(Qt::Horizontal, transport);
            positionSlider->setRange(0, 0);
            timeLabel = new QLabel(QStringLiteral("--:-- / --:--"), transport);
            auto *muteButton = new QToolButton(transport);
            muteButton->setAutoRaise(true);
            muteButton->setCheckable(true);
            muteButton->setIcon(speakerIcon(false));
            muteButton->setToolTip(tr("Mute"));
            QSlider *volumeSlider = new QSlider(Qt::Horizontal, transport);
            volumeSlider->setRange(0, 100);
            volumeSlider->setValue(80);
            volumeSlider->setFixedWidth(90);
            volumeSlider->setToolTip(tr("Volume"));
            transportLayout->addWidget(playPause);
            transportLayout->addWidget(positionSlider, 1);
            transportLayout->addWidget(timeLabel);
            transportLayout->addWidget(muteButton);
            transportLayout->addWidget(volumeSlider);
            transport->setVisible(false);
            hostLayout->addWidget(transport);

            videoPlayer = new QMediaPlayer(previewHost);
            auto *audio = new QAudioOutput(previewHost);
            audio->setVolume(volumeSlider->value() / 100.0);
            videoPlayer->setAudioOutput(audio);
            videoPlayer->setVideoOutput(videoOut);

            QObject::connect(volumeSlider, &QSlider::valueChanged, audio,
                             [audio, muteButton](int value) {
                                 if (muteButton->isChecked())
                                     muteButton->setChecked(false);
                                 audio->setVolume(value / 100.0);
                             });
            /* 喇叭图标可点：静音时音量归零，取消静音恢复到滑块音量。 */
            QObject::connect(muteButton, &QToolButton::toggled, audio,
                             [audio, muteButton, volumeSlider](bool muted) {
                                 muteButton->setIcon(speakerIcon(muted));
                                 muteButton->setToolTip(muted ? tr("Unmute") : tr("Mute"));
                                 audio->setVolume(
                                     muted ? 0.0 : volumeSlider->value() / 100.0);
                             });

            /* 播放/暂停用图标表达，状态变化时同步图标与提示。 */
            auto applyPlayIcon = [this, playPause, videoPlayer]() {
                const bool playing = videoPlayer->playbackState()
                    == QMediaPlayer::PlayingState;
                playPause->setIcon(style()->standardIcon(
                    playing ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
                playPause->setToolTip(playing ? tr("Pause") : tr("Play"));
            };
            QObject::connect(playPause, &QPushButton::clicked, previewHost,
                             [videoPlayer, applyPlayIcon]() {
                                 if (videoPlayer->playbackState()
                                     == QMediaPlayer::PlayingState)
                                     videoPlayer->pause();
                                 else
                                     videoPlayer->play();
                                 applyPlayIcon();
                             });
            QObject::connect(videoPlayer, &QMediaPlayer::playbackStateChanged,
                             previewHost,
                             [applyPlayIcon](QMediaPlayer::PlaybackState) {
                                 applyPlayIcon();
                             });
            QObject::connect(videoPlayer, &QMediaPlayer::durationChanged,
                             previewHost, [positionSlider](qint64 duration) {
                                 positionSlider->setRange(
                                     0, duration > INT_MAX ? INT_MAX
                                                           : static_cast<int>(duration));
                             });
            QObject::connect(videoPlayer, &QMediaPlayer::positionChanged,
                             previewHost,
                             [positionSlider, timeLabel, videoPlayer](qint64 pos) {
                                 if (!positionSlider->isSliderDown())
                                     positionSlider->setValue(
                                         pos > INT_MAX ? INT_MAX
                                                       : static_cast<int>(pos));
                                 timeLabel->setText(
                                     formatDuration(pos) + QStringLiteral(" / ")
                                     + formatDuration(videoPlayer->duration()));
                             });
            QObject::connect(positionSlider, &QSlider::sliderMoved,
                             videoPlayer, &QMediaPlayer::setPosition);
            QObject::connect(videoPlayer, &QMediaPlayer::errorOccurred,
                             previewHost,
                             [this, preview, previewStack, transport,
                              videoPlayer](QMediaPlayer::Error,
                                           const QString &message) {
                                 /* 后端缺失/解码失败时退回可读提示，不静默黑屏。 */
                                 videoPlayer->stop();
                                 previewStack->setCurrentWidget(preview);
                                 transport->setVisible(false);
                                 preview->setText(
                                     tr("Unable to play this video: %1").arg(message));
                             });
            /* 切走时暂停；切回视频分页时按当前选中行重新播放（和图片分页一样，
             * 进入分页就看到/听到第一个文件的预览）。 */
            QObject::connect(m_tabs, &QTabWidget::currentChanged, previewHost,
                             [this, page, table, videoPlayer, previewStack,
                              videoOut, transport, preview](int index) {
                                 if (m_tabs->widget(index) != page) {
                                     videoPlayer->pause();
                                     return;
                                 }
                                 const int row = table->currentRow();
                                 QTableWidgetItem *item =
                                     row >= 0 ? table->item(row, 0) : nullptr;
                                 if (item == nullptr)
                                     return;
                                 const QString name = item->text();
                                 const QString path = filePath(name);
                                 if (isVideoFile(name) && QFileInfo::exists(path)) {
                                     const QUrl source = QUrl::fromLocalFile(path);
                                     if (videoPlayer->source() != source)
                                         videoPlayer->setSource(source);
                                     videoPlayer->play();
                                     previewStack->setCurrentWidget(videoOut);
                                     transport->setVisible(true);
                                 } else {
                                     previewStack->setCurrentWidget(preview);
                                     transport->setVisible(false);
                                 }
                             });

            /* 记录到成员，供条目选中回调使用。 */
            m_videoPlayer = videoPlayer;
            m_videoStack = previewStack;
            m_videoOut = videoOut;
            m_videoTransport = transport;
        }
#endif
        if (!videoCapable)
            hostLayout->addWidget(preview, 1);

        splitter->addWidget(previewHost);
        splitter->setStretchFactor(1, 1);
    }

    /* 每个媒体分页与 ROM 页一样显示 文件名 / 大小 / 文件状态。 */
    int rowCount = 0;
    for (guint i = 0; i < m_detail->media->len; i++) {
        const RhMediaFile *media =
            static_cast<const RhMediaFile *>(g_ptr_array_index(m_detail->media, i));
        if (g_strcmp0(media->kind, kind.toUtf8().constData()) == 0)
            rowCount++;
    }
    table->setColumnCount(3);
    table->setRowCount(rowCount);
    table->setHorizontalHeaderLabels({tr("Filename"), tr("Size"), tr("File Status")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);

    int row = 0;
    for (guint i = 0; i < m_detail->media->len; i++) {
        const RhMediaFile *media =
            static_cast<const RhMediaFile *>(g_ptr_array_index(m_detail->media, i));
        if (g_strcmp0(media->kind, kind.toUtf8().constData()) != 0)
            continue;
        const QString filename =
            QString::fromUtf8(media->filename != nullptr ? media->filename : "");
        const int status = fileStatus(filename, media->has_size ? media->size : -1);
        table->setItem(row, 0, new QTableWidgetItem(filename));
        table->setItem(row, 1, new QTableWidgetItem(
            media->has_size ? formatBytes(media->size) : QString()));
        table->setItem(row, 2, new QTableWidgetItem(statusText(status)));
        row++;
    }
    setupTableColumns(table, QStringLiteral("tableColumns/detail/media/") + kind);
    rh_ui::enableBlankClickClear(table);
    layout->addWidget(splitter, 1);

    QPushButton *open = new QPushButton(
        externalPlayer ? tr("Open with External Player") : tr("Open with System Application"),
        page);
    open->setEnabled(false);

    QHBoxLayout *ops = new QHBoxLayout();
    QPushButton *install = new QPushButton(tr("Install"), page);
    QPushButton *replace = new QPushButton(tr("Replace"), page);
    install->setEnabled(false);
    replace->setEnabled(false);
    QPushButton *rename = new QPushButton(tr("Rename"), page);
    QPushButton *park = new QPushButton(tr("Move File to Recycle Bin"), page);
    QPushButton *remove = new QPushButton(tr("Delete This Record (and File)"), page);
    install->setToolTip(tr("Fill a missing entry with a file, or — with no row selected — "
                           "add a new file of this page's type."));
    replace->setToolTip(tr("Replace the selected existing file; the old file goes to "
                           "the recycle bin."));
    rename->setToolTip(tr("Rename the file on disk; changing the extension asks for "
                          "confirmation first"));
    park->setToolTip(tr("Move the file to the recycle bin but keep its record; the row "
                        "stays and the status becomes Missing. Restore from the recycle "
                        "bin or use Install later."));
    remove->setToolTip(tr("Move the file to the recycle bin and delete its record (the "
                          "row disappears). Also works on a Missing entry — it just "
                          "drops the record."));
    ops->addWidget(open);
    ops->addStretch(1);
    ops->addWidget(install);
    ops->addWidget(replace);
    ops->addWidget(rename);
    ops->addWidget(park);
    ops->addWidget(remove);
    layout->addLayout(ops);

    auto currentName = [table]() -> QString {
        const int currentRow = table->currentRow();
        QTableWidgetItem *item =
            currentRow >= 0 ? table->item(currentRow, 0) : nullptr;
        return item != nullptr ? item->text() : QString();
    };

    auto updateInstallState = [this, install, replace, currentName]() {
        const QString filename = currentName();
        const bool missing = !filename.isEmpty() && fileStatus(filename, -1) == 1;
        install->setEnabled(filename.isEmpty() || missing);
        replace->setEnabled(!filename.isEmpty() && !missing);
    };

    QObject::connect(table, &QTableWidget::itemSelectionChanged, this,
                     [this, page, preview, open, park, currentName,
                      updateInstallState]() {
                         const QString filename = currentName();
                         open->setEnabled(!filename.isEmpty());
                         /* A 只在文件确实在磁盘上时有意义；缺失/未选中时禁用，B 始终可用。 */
                         park->setEnabled(!filename.isEmpty()
                                          && fileStatus(filename, -1) != 1);
                         updateInstallState();
                         if (filename.isEmpty() || preview == nullptr) {
#ifdef RH_MULTIMEDIA
                             if (m_videoPlayer != nullptr)
                                 m_videoPlayer->stop();
#endif
                             return;
                         }
                         const QString path = filePath(filename);
                         const QFileInfo info(path);
#ifdef RH_MULTIMEDIA
                         /* 视频分页：文件在磁盘上就地播放；其它情况停止播放器，
                          * 落到下面的文本提示（缺失/无法播放时仍有指引）。
                          * 播放器只属于视频分页，其它分页选中条目时只停止，
                          * 不去动别的分页的预览控件。 */
                         if (m_videoPlayer != nullptr) {
                             const bool videoPage = m_videoStack != nullptr
                                 && m_videoStack->indexOf(preview) >= 0;
                             if (videoPage && isVideoFile(filename) && info.exists()) {
                                 const QUrl source = QUrl::fromLocalFile(path);
                                 if (m_videoPlayer->source() != source)
                                     m_videoPlayer->setSource(source);
                                 /* 构建期自动选中第一条时分页还没显示：只预载，
                                  * 真正切到视频分页时再开始播放。 */
                                 if (m_tabs != nullptr
                                     && m_tabs->currentWidget() == page)
                                     m_videoPlayer->play();
                                 else
                                     m_videoPlayer->pause();
                                 m_videoStack->setCurrentWidget(m_videoOut);
                                 m_videoTransport->setVisible(true);
                                 return;
                             }
                             m_videoPlayer->stop();
                             m_videoPlayer->setSource(QUrl());
                             if (videoPage) {
                                 m_videoStack->setCurrentWidget(preview);
                                 m_videoTransport->setVisible(false);
                             }
                         }
#endif
                         if (isVideoFile(filename)) {
                             /* 优先显示系统缩略图（首帧），拿不到再给播放指引。 */
                             preview->setPixmap(QPixmap());
#ifdef Q_OS_WIN
                             const QImage frame = shellThumbnail(path, 720);
                             if (!frame.isNull()) {
                                 preview->setPixmap(QPixmap::fromImage(frame));
                                 return;
                             }
#endif
                             preview->setText(
                                 tr("Video: %1\nSize: %2\nUse “Open” below to play "
                                    "it with the system player.")
                                     .arg(filename)
                                     .arg(rh_ui::formatSize(info.size())));
                             return;
                         }
                         if (!isImageFile(filename)) {
                             /* 说明等文本文件直接显示开头内容。 */
                             QFile file(path);
                             if (file.open(QIODevice::ReadOnly)) {
                                 const QByteArray head = file.read(4000);
                                 file.close();
                                 if (!head.contains('\0')) {
                                     preview->setPixmap(QPixmap());
                                     preview->setText(QString::fromUtf8(head));
                                     return;
                                 }
                             }
                             preview->setPixmap(QPixmap());
                             preview->setText(
                                 tr("No preview for this file type: %1").arg(filename));
                             return;
                         }
                         preview->setText(tr("Loading…"));
                         /* rebuild() 会销毁旧分页的预览控件，而解码任务仍在
                          * 线程池里跑；回写前必须确认控件还活着，否则崩溃。 */
                         QPointer<QLabel> guard(preview);
                         ThumbnailTask *task =
                             new ThumbnailTask(path, QSize(720, 480));
                         QObject::connect(task, &ThumbnailTask::ready, this,
                                          [this, guard, path](const QString &loaded,
                                                              const QImage &image) {
                                              if (guard.isNull() || loaded != path)
                                                  return;
                                              if (image.isNull()) {
                                                  guard->setText(
                                                      tr("Unable to decode: %1").arg(path));
                                                  return;
                                              }
                                              guard->setPixmap(QPixmap::fromImage(image));
                                          });
                         QThreadPool::globalInstance()->start(task);
                     });

    /* 点空白处清空当前行时选中未必变化；单独刷新按钮状态，让「补入」回到
     * 追加语义（不重复触发预览加载）。 */
    QObject::connect(table, &QTableWidget::currentCellChanged, this,
                     [this, open, park, currentName,
                      updateInstallState](int, int, int, int) {
                         const QString filename = currentName();
                         open->setEnabled(!filename.isEmpty());
                         park->setEnabled(!filename.isEmpty()
                                          && fileStatus(filename, -1) != 1);
                         updateInstallState();
                     });

    QObject::connect(table, &QTableWidget::cellDoubleClicked, this,
                     [this, kind, table](int row, int) {
                         QTableWidgetItem *item = table->item(row, 0);
                         const QString filename = item != nullptr ? item->text() : QString();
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
        if (filename.isEmpty())
            addFile(kind);
        else
            installFile(kind, filename, false);
    });
    QObject::connect(replace, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            installFile(kind, filename, true);
    });
    QObject::connect(rename, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            renameFile(kind, filename);
    });
    QObject::connect(park, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            parkFile(kind, filename);
    });
    QObject::connect(remove, &QPushButton::clicked, this, [this, kind, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            removeFile(kind, filename);
    });
    /* 打开这一页就先预览第一条，省去多点一次。 */
    park->setEnabled(false);
    updateInstallState();
    if (table->rowCount() > 0)
        table->selectRow(0);
    else
        updateInstallState();
    setListRowHeights(splitter, table);

    return page;
}

QWidget *DetailWindow::buildDescriptionTab()
{
    QWidget *page = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(page);

    QList<const RhMediaFile *> intro;
    for (guint i = 0; i < m_detail->media->len; i++) {
        const RhMediaFile *media =
            static_cast<const RhMediaFile *>(g_ptr_array_index(m_detail->media, i));
        if (g_strcmp0(media->kind, "intro") == 0 && media->filename != nullptr)
            intro.append(media);
    }
    /* 与其他媒体分页一致：文件列表在上、内容预览在下；列表即使为空也
     * 保留表头（文件名 / 大小 / 文件状态）和底部操作按钮。 */
    QSplitter *splitter = new QSplitter(Qt::Vertical, page);
    const int introCount = intro.size();
    QTableWidget *table = new QTableWidget(introCount, 3, splitter);
    splitter->addWidget(table);
    table->setHorizontalHeaderLabels(
        {tr("Filename"), tr("Size"), tr("File Status")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setMinimumHeight(110);
    for (int r = 0; r < introCount; r++) {
        const RhMediaFile *media = intro[r];
        const QString filename = QString::fromUtf8(media->filename);
        const int status = fileStatus(filename, media->has_size ? media->size : -1);
        table->setItem(r, 0, new QTableWidgetItem(filename));
        table->setItem(r, 1, new QTableWidgetItem(
            media->has_size ? formatBytes(media->size) : QString()));
        table->setItem(r, 2, new QTableWidgetItem(
            status == 1 ? tr("Missing")
                        : status == 2 ? tr("Size mismatch") : tr("OK")));
    }
    setupTableColumns(table, QStringLiteral("tableColumns/detail/intro"));
    rh_ui::enableBlankClickClear(table);

    QPlainTextEdit *text = new QPlainTextEdit(splitter);
    splitter->addWidget(text);
    text->setReadOnly(true);
    QString body;
    const gchar *description = m_detail->game->description;
    if (description != nullptr && *description != '\0') {
        body = QString::fromUtf8(description);
    } else {
        for (const RhMediaFile *media : intro) {
            const QString path = filePath(QString::fromUtf8(media->filename));
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly))
                continue;
            QByteArray bytes = file.readAll();
            if (bytes.startsWith("\xEF\xBB\xBF"))
                bytes.remove(0, 3);
            const QString content = QString::fromUtf8(bytes);
            if (!content.trimmed().isEmpty()) {
                body = content;
                break;
            }
        }
    }
    text->setPlainText(body.isEmpty() ? tr("(No description)") : body);
    layout->addWidget(splitter, 1);

    QPushButton *open = new QPushButton(tr("Open with System Application"), page);
    open->setEnabled(false);
    QHBoxLayout *ops = new QHBoxLayout();
    QPushButton *install = new QPushButton(tr("Install"), page);
    QPushButton *replace = new QPushButton(tr("Replace"), page);
    install->setEnabled(false);
    replace->setEnabled(false);
    QPushButton *rename = new QPushButton(tr("Rename"), page);
    QPushButton *park = new QPushButton(tr("Move File to Recycle Bin"), page);
    QPushButton *remove = new QPushButton(tr("Delete This Record (and File)"), page);
    install->setToolTip(tr("Fill a missing entry with a file, or — with no row selected — "
                           "add a new file of this page's type."));
    replace->setToolTip(tr("Replace the selected existing file; the old file goes to "
                           "the recycle bin."));
    ops->addWidget(open);
    ops->addStretch(1);
    ops->addWidget(install);
    ops->addWidget(replace);
    ops->addWidget(rename);
    ops->addWidget(park);
    ops->addWidget(remove);
    layout->addLayout(ops);

    auto currentName = [table]() -> QString {
        const int currentRow = table->currentRow();
        QTableWidgetItem *item =
            currentRow >= 0 ? table->item(currentRow, 0) : nullptr;
        return item != nullptr ? item->text() : QString();
    };
    auto updateInstallState = [this, install, replace, currentName]() {
        const QString filename = currentName();
        const bool missing = !filename.isEmpty() && fileStatus(filename, -1) == 1;
        install->setEnabled(filename.isEmpty() || missing);
        replace->setEnabled(!filename.isEmpty() && !missing);
    };
    auto syncButtons = [this, open, park, currentName, updateInstallState]() {
        const QString filename = currentName();
        open->setEnabled(!filename.isEmpty());
        park->setEnabled(!filename.isEmpty() && fileStatus(filename, -1) != 1);
        updateInstallState();
    };
    QObject::connect(table, &QTableWidget::itemSelectionChanged, this, syncButtons);
    /* 点空白处清空当前行时要同样刷新，否则「补入」停在禁用。 */
    QObject::connect(table, &QTableWidget::currentCellChanged, this,
                     [syncButtons](int, int, int, int) { syncButtons(); });
    park->setEnabled(false);
    updateInstallState();
    QObject::connect(table, &QTableWidget::cellDoubleClicked, this,
                     [this, table](int row, int) {
                         QTableWidgetItem *item = table->item(row, 0);
                         if (item == nullptr)
                             return;
                         const QString filename = item->text();
                         if (fileStatus(filename, -1) == 1)
                             installFile(QStringLiteral("intro"), filename, false);
                         else
                             QDesktopServices::openUrl(
                                 QUrl::fromLocalFile(filePath(filename)));
                     });
    QObject::connect(open, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(filePath(filename)));
    });
    QObject::connect(install, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (filename.isEmpty())
            addFile(QStringLiteral("intro"));
        else
            installFile(QStringLiteral("intro"), filename, false);
    });
    QObject::connect(replace, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            installFile(QStringLiteral("intro"), filename, true);
    });
    QObject::connect(rename, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            renameFile(QStringLiteral("intro"), filename);
    });
    QObject::connect(park, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            parkFile(QStringLiteral("intro"), filename);
    });
    QObject::connect(remove, &QPushButton::clicked, this, [this, currentName]() {
        const QString filename = currentName();
        if (!filename.isEmpty())
            removeFile(QStringLiteral("intro"), filename);
    });
    for (int r = 0; r < table->rowCount(); r++) {
        QTableWidgetItem *item = table->item(r, 0);
        if (item != nullptr && fileStatus(item->text(), -1) == 1) {
            table->selectRow(r);
            break;
        }
    }
    if (table->currentRow() < 0 && table->rowCount() > 0)
        table->selectRow(0);
    updateInstallState();
    setListRowHeights(splitter, table);

    return page;
}

void DetailWindow::installFile(const QString &kind, const QString &filename, bool replace)
{
    const QString target = filePath(filename);
    /* 补入/替换不按类型过滤：扩展名是否合适由核心的替换类型检查与用户判断，
     * 选择框里默认就能看到全部文件。 */
    /* 补入/替换的源文件在游戏目录之外，起始目录沿用主窗口的“上次导入来源”，
     * 而不是游戏目录本身。 */
    QString startDir;
    QSettings settings;
    const QString last =
        settings.value(QStringLiteral("import/lastSource")).toString();
    if (!last.isEmpty() && QFileInfo(last).isDir()) {
        startDir = last;
    } else {
        const QString parent = QFileInfo(m_root).absolutePath();
        if (!parent.isEmpty() && parent != m_root && QFileInfo(parent).isDir())
            startDir = parent;
    }
    const QString source = QFileDialog::getOpenFileName(
        this, replace ? tr("Replace File") : tr("Import Missing File"), startDir,
        fileTypeFilters(kind, m_rules,
                        m_detail != nullptr && m_detail->game != nullptr
                            ? m_detail->game->platform : nullptr));
    if (source.isEmpty())
        return;
    settings.setValue(QStringLiteral("import/lastSource"),
                      QFileInfo(source).absolutePath());

    if (replace && QFileInfo::exists(target)) {
        const QString newSourceName = QFileInfo(source).fileName();
        const QString oldAbsolutePath = QDir::toNativeSeparators(
            QFileInfo(target).absoluteFilePath());
        if (QMessageBox::question(
                this, tr("Replace File"),
                tr("New file will replace into the library: %1 → %2\n"
                   "The old file will be moved to the library's recycle bin: %3")
                    .arg(newSourceName, filename, oldAbsolutePath),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            != QMessageBox::Yes)
            return;
        const QByteArray root = m_root.toUtf8();
        const QByteArray dirPath = m_dirPath.toUtf8();
        const QByteArray name = filename.toUtf8();
        const QByteArray kindUtf8 = kind.toUtf8();
#ifdef RH_MULTIMEDIA
        releaseVideoSource();
#endif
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

void DetailWindow::addFile(const QString &kind)
{
    /* 未选中任何行 = 该分页这一类型还没有这个文件：直接选一个源文件追加记录。
     * 与主窗口导入一致，不按类型过滤，任何文件都能选。 */
    QString startDir;
    QSettings settings;
    const QString last =
        settings.value(QStringLiteral("import/lastSource")).toString();
    if (!last.isEmpty() && QFileInfo(last).isDir())
        startDir = last;

    const QString source = QFileDialog::getOpenFileName(
        this, tr("Add File"), startDir,
        fileTypeFilters(kind, m_rules,
                        m_detail != nullptr && m_detail->game != nullptr
                            ? m_detail->game->platform : nullptr));
    if (source.isEmpty())
        return;
    settings.setValue(QStringLiteral("import/lastSource"),
                      QFileInfo(source).absolutePath());

    const QByteArray root = m_root.toUtf8();
    const QByteArray id = m_gameId.toUtf8();
    const QByteArray src = QDir::toNativeSeparators(source).toUtf8();
    const QByteArray kindUtf8 = kind.toUtf8();
    RhManageFileResult result = {};
    QGuiApplication::setOverrideCursor(Qt::WaitCursor);
    const RhErr err = rh_manage_add_file(
        m_store, root.constData(), id.constData(),
        kind.isEmpty() ? nullptr : kindUtf8.constData(), src.constData(), &result);
    QGuiApplication::restoreOverrideCursor();

    if (err == RH_ERR_EXISTS) {
        QMessageBox::warning(
            this, tr("Add Failed"),
            tr("Too many files with a similar name in this page; rename the source "
               "file and try again."));
        return;
    }
    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Add Failed"),
            tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }

    const QString added = result.target_path != nullptr
        ? QFileInfo(QString::fromUtf8(result.target_path)).fileName()
        : QFileInfo(source).fileName();
    rh_manage_file_result_clear(&result);
    QMessageBox::information(this, tr("File Added"),
                             tr("Added to the library: %1").arg(added));
    rebuild();
}

void DetailWindow::renameFile(const QString &kind, const QString &filename)
{
    const QString oldBase = QFileInfo(filename).fileName();
    bool ok = false;
    const QString newName =
        QInputDialog::getText(this, tr("Rename File"),
                              tr("New filename:"), QLineEdit::Normal, oldBase, &ok)
            .trimmed();
    if (!ok || newName.isEmpty() || newName == oldBase)
        return;

    /* 允许改后缀，但要先说清后果（例如 .chd 改成 .bin 模拟器可能不认）。 */
    const QString oldSuffix = QFileInfo(oldBase).suffix();
    const QString newSuffix = QFileInfo(newName).suffix();
    if (newSuffix.compare(oldSuffix, Qt::CaseInsensitive) != 0) {
        const QString question =
            oldSuffix.isEmpty()
                ? tr("The new name adds the extension \"%1\" to a file that had none. "
                     "Continue?").arg(newSuffix)
                : newSuffix.isEmpty()
                      ? tr("The new name removes the extension \"%1\". Continue?")
                            .arg(oldSuffix)
                      : tr("The extension changes from \"%1\" to \"%2\". The record keeps "
                           "its current type, and emulators or frontends may no longer "
                           "recognise the file. Continue?")
                            .arg(oldSuffix, newSuffix);
        if (QMessageBox::warning(this, tr("Change Extension"), question,
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            != QMessageBox::Yes)
            return;
    }

    const QByteArray root = m_root.toUtf8();
    const QByteArray id = m_gameId.toUtf8();
    const QByteArray oldName = filename.toUtf8();
    const QByteArray newNameUtf8 = newName.toUtf8();
    const QByteArray kindUtf8 = kind.toUtf8();
#ifdef RH_MULTIMEDIA
    releaseVideoSource();
#endif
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
                             tr("Invalid name: use a plain file name without path "
                                "separators."));
        return;
    }
    if (err != RH_OK) {
        QMessageBox::warning(this, tr("Rename Failed"),
                             tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    rebuild();
}

void DetailWindow::parkFile(const QString &kind, const QString &filename)
{
    /* A：把文件移入库内回收库，但保留记录。磁盘上没了文件，fileStatus 会
     * 自动显示“缺失”，行仍在，所以补入/替换与回收库还原都还有对象可用。 */
    const QString fullPath =
        QDir(m_root).filePath(QDir(m_dirPath).filePath(filename));
    if (!QFileInfo::exists(fullPath)) {
        QMessageBox::information(
            this, tr("Park File"),
            tr("%1 is no longer on disk; there is nothing to move to the recycle bin.")
                .arg(filename));
        return;
    }
    const QString question =
        tr("%1 will be moved to the library's recycle bin, but its record stays "
           "in the library and the status becomes \"Missing\". Restore it from "
           "Manage Games ▸ Recycle Bin, or click Import / Replace to install a "
           "new file.")
            .arg(filename);
    if (QMessageBox::question(this, tr("Park File"), question,
                              QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No)
        != QMessageBox::Yes)
        return;

    const QByteArray root = m_root.toUtf8();
    const QByteArray dirPath = m_dirPath.toUtf8();
    const QByteArray name = filename.toUtf8();
    const QByteArray kindUtf8 = kind.toUtf8();
#ifdef RH_MULTIMEDIA
    releaseVideoSource();
#endif
    const RhErr err = rh_trash_discard_file(
        m_store, root.constData(), dirPath.constData(), name.constData(),
        kind.isEmpty() ? nullptr : kindUtf8.constData());
    if (err != RH_OK) {
        QMessageBox::warning(this, tr("Park Failed"),
                             tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    rebuild();
}

void DetailWindow::removeFile(const QString &kind, const QString &filename)
{
    /* B：删除该条记录（及文件）。文件在磁盘上 → 进回收库 + 删记录；文件已
     * 不在（缺失）→ 只删记录，回收库里没有东西可还原，提示必须说清楚。 */
    const QString fullPath =
        QDir(m_root).filePath(QDir(m_dirPath).filePath(filename));
    const QString question = QFileInfo::exists(fullPath)
        ? tr("%1 will be moved to the recycle bin and its record deleted from "
             "the library (the row disappears). Restore it from Manage Games ▸ "
             "Recycle Bin; otherwise you must re-import to recreate this entry.")
              .arg(filename)
        : tr("%1 is no longer on disk; this deletes its record from the library "
             "(the row disappears). This cannot be undone.")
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
#ifdef RH_MULTIMEDIA
    releaseVideoSource();
#endif
    const RhErr err = rh_trash_file(
        m_store, root.constData(), dirPath.constData(), name.constData(),
        kind.isEmpty() ? nullptr : kindUtf8.constData(), nullptr);
    if (err != RH_OK) {
        QMessageBox::warning(this, tr("Delete Failed"),
                             tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    /* 删掉一条 ROM 记录后，游戏目录里已有的 m3u 还指着它，要按剩余碟重写。 */
    if (kind.isEmpty())
        rh_manage_refresh_playlists(m_store, root.constData(), m_gameId.toUtf8().constData());
    rebuild();
}

#ifdef RH_MULTIMEDIA
void DetailWindow::releaseVideoSource()
{
    if (m_videoPlayer == nullptr)
        return;
    /* 停播并断开源：播放器仍占着文件句柄时，Windows 会拒绝移动/删除，
     * 表现为“删除失败：错误：i/o error”。 */
    m_videoPlayer->stop();
    m_videoPlayer->setSource(QUrl());
}
#endif

#include "window-detail.moc"
