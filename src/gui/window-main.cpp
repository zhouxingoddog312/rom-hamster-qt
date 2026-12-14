#include "window-main.h"

#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>
#include <QVector>

#include <QApplication>

#include <algorithm>

#include "config-editor-dialog.h"
#include "config-paths.h"
#include "dat-dialog.h"
#include "dedup-dialog.h"
#include "dialog-buttons.h"
#include "export-dialog.h"
#include "import-confirm-dialog.h"
#include "import-dups-dialog.h"
#include "import-job.h"
#include "model-games.h"
#include "rh-version.h"
#include "settings-dialog.h"
#include "trash-dialog.h"
#include "trash.h"
#include "window-detail.h"

namespace {

/* 查重进度：把核心的逐文件回调转成进度条更新，返回 FALSE 表示取消。 */
struct DupProgressCtx {
    QProgressDialog *dialog = nullptr;
    int base = 0;       /* 前面几个计划的文件数累计 */
    int grandTotal = 0; /* 全部计划的文件总数 */
};

gboolean dupProgressCallback(guint done, guint total, const gchar *filename,
                             gpointer data)
{
    auto *ctx = static_cast<DupProgressCtx *>(data);
    QProgressDialog *dialog = ctx->dialog;
    const int overallTotal =
        ctx->grandTotal > 0 ? ctx->grandTotal : static_cast<int>(total);
    const int current = ctx->base + static_cast<int>(done);

    dialog->setMaximum(overallTotal > 0 ? overallTotal : 1);
    dialog->setValue(current);
    dialog->setLabelText(
        QCoreApplication::translate("MainWindow", "Checking duplicates (%1/%2): %3")
            .arg(current + 1)
            .arg(overallTotal)
            .arg(QString::fromUtf8(filename != nullptr ? filename : "")));
    QCoreApplication::processEvents();
    return !dialog->wasCanceled();
}

} // namespace

MainWindow::MainWindow(RhStore *store, const QString &dbPath, const QString &root,
                       RhPlatformRules *rules, QWidget *parent)
    : QMainWindow(parent),
      m_store(store),
      m_dbPath(dbPath),
      m_root(root),
      m_rules(rules)
{
    setWindowTitle(QStringLiteral("rom-hamster"));
    resize(1240, 800);
    setAcceptDrops(true);

    m_model = new GameTableModel(m_store, this);

    buildActions();
    buildToolBar();

    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setWordWrap(false);
    m_table->setSortingEnabled(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_table->verticalHeader()->setDefaultSectionSize(24);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    setCentralWidget(m_table);

    m_statusLabel = new QLabel(this);
    statusBar()->addWidget(m_statusLabel);
    m_libraryLabel = new QLabel(this);
    statusBar()->addPermanentWidget(m_libraryLabel);

    connect(m_table, &QTableView::doubleClicked, this,
            [this](const QModelIndex &) { openCurrentDetail(); });
    connect(m_table->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current) {
                const bool actionable = m_store != nullptr && !m_readOnly
                                        && current.isValid();
                m_detailAction->setEnabled(m_store != nullptr && current.isValid());
                m_deleteAction->setEnabled(actionable);
            });
    connect(m_model, &QAbstractItemModel::rowsInserted, this, &MainWindow::updateStatus);
    connect(m_model, &QAbstractItemModel::modelReset, this, &MainWindow::updateStatus);
    connect(m_model, &GameTableModel::errorOccurred, this, [this](const QString &message) {
        statusBar()->showMessage(tr("Query failed: %1").arg(message), 8000);
    });

    m_detailAction->setEnabled(false);
    applyStoreState();
}

void MainWindow::openLibrary(RhStore *store, const QString &dbPath, const QString &root,
                             RhPlatformRules *rules)
{
    m_store = store;
    m_dbPath = dbPath;
    m_root = root;
    m_rules = rules;
    m_readOnly = m_store != nullptr && store_is_read_only(m_store);
    applyStoreState();
}

void MainWindow::applyStoreState()
{
    if (m_store == nullptr) {
        m_readOnly = false;
        m_model->setStore(nullptr);
        setLibraryActionsEnabled(false);
        if (m_detailAction != nullptr)
            m_detailAction->setEnabled(false);
        if (m_deleteAction != nullptr)
            m_deleteAction->setEnabled(false);
        setWindowTitle(QStringLiteral("rom-hamster"));
        if (m_libraryLabel != nullptr)
            m_libraryLabel->setText(tr("No library open"));
        if (m_statusLabel != nullptr)
            m_statusLabel->setText(
                tr("No library open — use Manage Games ▸ Switch Library Directory to choose a library folder."));
        refreshPlatforms();
        return;
    }

    setLibraryActionsEnabled(true);
    m_detailAction->setEnabled(false);
    m_deleteAction->setEnabled(false);
    setWindowTitle(QStringLiteral("rom-hamster — %1").arg(QDir::toNativeSeparators(m_root)));
    if (m_libraryLabel != nullptr)
        m_libraryLabel->setText(tr("Library: %1").arg(QDir::toNativeSeparators(m_root)));

    if (m_readOnly) {
        m_importAction->setEnabled(false);
        m_importFilesAction->setEnabled(false);
        m_deleteAction->setEnabled(false);
        m_trashAction->setEnabled(false);
        statusBar()->showMessage(
            tr("This library was created by a newer version of rom-hamster and is open in read-only mode."));
    } else {
        statusBar()->clearMessage();
    }

    m_model->setStore(m_store);
    m_model->reload();
    refreshPlatforms();
    updateStatus();
}

void MainWindow::setLibraryActionsEnabled(bool enabled)
{
    for (QAction *action : m_libraryActions)
        action->setEnabled(enabled);
}

void MainWindow::buildActions()
{
    m_openLibraryAction = new QAction(tr("Switch Library Directory"), this);
    m_openLibraryAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    connect(m_openLibraryAction, &QAction::triggered, this,
            &MainWindow::openLibraryRequested);

    m_importAction = new QAction(tr("Import Directory"), this);
    m_importAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    connect(m_importAction, &QAction::triggered, this, &MainWindow::chooseAndImport);

    m_importFilesAction = new QAction(tr("Import Files"), this);
    m_importFilesAction->setShortcut(
        QKeySequence(QStringLiteral("Ctrl+Shift+I")));
    connect(m_importFilesAction, &QAction::triggered, this,
            &MainWindow::chooseAndImportFiles);

    m_refreshAction = new QAction(tr("Refresh List"), this);
    m_refreshAction->setShortcut(QKeySequence::Refresh);
    connect(m_refreshAction, &QAction::triggered, this, [this]() {
        m_model->reload();
        refreshPlatforms();
        updateStatus();
    });

    QAction *openDir = new QAction(tr("Open Library Directory"), this);
    connect(openDir, &QAction::triggered, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_root));
    });

    QAction *datSources = new QAction(tr("DAT Downloads"), this);
    connect(datSources, &QAction::triggered, this, [this]() {
        DatDialog dialog(m_dbPath, this);
        dialog.exec();
    });

    m_deleteAction = new QAction(tr("Delete Game"), this);
    m_deleteAction->setShortcut(QKeySequence::Delete);
    connect(m_deleteAction, &QAction::triggered, this,
            &MainWindow::deleteCurrentGame);

    m_trashAction = new QAction(tr("Recycle Bin"), this);
    connect(m_trashAction, &QAction::triggered, this, [this]() {
        TrashDialog dialog(m_store, m_root, this);
        dialog.exec();
        m_model->reload();
        refreshPlatforms();
        updateStatus();
    });

    QAction *findDuplicates = new QAction(tr("Find Duplicates"), this);
    connect(findDuplicates, &QAction::triggered, this, [this]() {
        DedupDialog dialog(m_dbPath, m_root, this);
        dialog.exec();
    });

    QAction *quit = new QAction(tr("Quit"), this);
    quit->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(quit, &QAction::triggered, this, &QWidget::close);

    m_detailAction = new QAction(tr("View Details"), this);
    m_detailAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Return")));
    connect(m_detailAction, &QAction::triggered, this, &MainWindow::openCurrentDetail);
    addAction(m_detailAction);

    QAction *about = new QAction(tr("About rom-hamster"), this);
    connect(about, &QAction::triggered, this, [this]() {
        QMessageBox::about(
            this, tr("About rom-hamster"),
            tr("<b>rom-hamster</b> %1<br/>Dual-platform ROM Library Manager<br/><br/>"
               "<b>Workflow</b><br/>"
               "Import Games: bring ROMs, archives, media, and patches into the library.<br/>"
               "Manage Games: search and filter the library, view details, maintain DAT sources, "
               "and find duplicates.<br/>"
               "Export Games: generate front-end manifests (ES-DE, EmulationStation, Pegasus).<br/><br/>"
               "Qt %2<br/>"
               "Repository: <a href=\"%3\">%3</a><br/>Report issues: <a href=\"%4\">%4</a>")
                .arg(QString::fromLatin1(RH_VERSION),
                     QString::fromLatin1(qVersion()),
                     QString::fromLatin1(RH_REPO_URL),
                     QString::fromLatin1(RH_ISSUES_URL)));
    });

    QAction *exportManifest = new QAction(tr("Export Front-end"), this);
    connect(exportManifest, &QAction::triggered, this, [this]() {
        ExportDialog dialog(m_dbPath, m_root, m_rules, this);
        dialog.exec();
    });

    QAction *programSettings = new QAction(tr("Program Settings"), this);
    connect(programSettings, &QAction::triggered, this, [this]() {
        SettingsDialog dialog(m_dbPath, m_root, this);
        dialog.exec();
    });

    QAction *platformRules = new QAction(tr("Platform Rules"), this);
    connect(platformRules, &QAction::triggered, this, [this]() {
        ConfigEditorDialog dialog(ConfigKind::PlatformRules, guiPlatformsOverridePath(),
                                  guiDataFile(QStringLiteral("platforms.conf")),
                                  tr("Platform Rules"), this);
        dialog.exec();
    });

    QAction *datSourceList = new QAction(tr("DAT Source List"), this);
    connect(datSourceList, &QAction::triggered, this, [this]() {
        ConfigEditorDialog dialog(ConfigKind::DatSources, guiDatSourcesOverridePath(),
                                  guiDataFile(QStringLiteral("dats/sources.conf")),
                                  tr("DAT Source List"), this);
        dialog.exec();
    });

    QAction *frontendSpecs = new QAction(tr("Front-end Specs"), this);
    connect(frontendSpecs, &QAction::triggered, this, [this]() {
        const QStringList specs = guiFrontendSpecFiles();
        if (specs.isEmpty()) {
            QMessageBox::information(
                this, tr("Front-end Specs"),
                tr("No front-end specification files were found."));
            return;
        }
        bool ok = false;
        const QString chosen = QInputDialog::getItem(
            this, tr("Front-end Specs"), tr("Specification:"), specs, 0, false, &ok);
        if (!ok || chosen.isEmpty())
            return;
        const QString target = QDir(guiFrontendsOverrideDir())
                                   .filePath(QFileInfo(chosen).completeBaseName()
                                             + QStringLiteral(".conf"));
        ConfigEditorDialog dialog(ConfigKind::FrontendSpec, target, chosen,
                                  tr("Front-end Specs"), this);
        dialog.exec();
    });

    QAction *openConfigDir = new QAction(tr("Open Config Directory"), this);
    connect(openConfigDir, &QAction::triggered, this, [this]() {
        const QString dir = guiConfigDir();
        if (!QDir().mkpath(dir)) {
            QMessageBox::warning(this, tr("Open Config Directory"),
                                 tr("Cannot create the configuration directory: %1")
                                     .arg(QDir::toNativeSeparators(dir)));
            return;
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });

    /* 这些动作依赖已打开的库；无库启动时先禁用。 */
    m_libraryActions = { m_importAction, m_importFilesAction, m_refreshAction,
                         m_deleteAction, m_trashAction,
                         datSources, findDuplicates, openDir,
                         exportManifest, programSettings };

    QMenu *importMenu = menuBar()->addMenu(tr("Import Games"));
    importMenu->addAction(m_importAction);
    importMenu->addAction(m_importFilesAction);

    QMenu *manageMenu = menuBar()->addMenu(tr("Manage Games"));
    manageMenu->addAction(m_openLibraryAction);
    manageMenu->addSeparator();
    manageMenu->addAction(m_refreshAction);
    manageMenu->addAction(m_detailAction);
    manageMenu->addAction(m_deleteAction);
    manageMenu->addSeparator();
    manageMenu->addAction(m_trashAction);
    manageMenu->addAction(findDuplicates);
    manageMenu->addSeparator();
    manageMenu->addAction(openDir);
    manageMenu->addSeparator();
    manageMenu->addAction(quit);

    QMenu *exportMenu = menuBar()->addMenu(tr("Export Games"));
    exportMenu->addAction(exportManifest);

    QMenu *settingsMenu = menuBar()->addMenu(tr("Settings"));
    settingsMenu->addAction(programSettings);
    settingsMenu->addSeparator();
    settingsMenu->addAction(platformRules);
    settingsMenu->addAction(datSources);
    settingsMenu->addAction(datSourceList);
    settingsMenu->addAction(frontendSpecs);
    settingsMenu->addSeparator();
    settingsMenu->addAction(openConfigDir);

    QMenu *aboutMenu = menuBar()->addMenu(tr("About"));
    aboutMenu->addAction(about);
}

void MainWindow::buildToolBar()
{
    QToolBar *bar = addToolBar(tr("Main Toolbar"));
    bar->setMovable(false);
    bar->addAction(m_importAction);
    bar->addAction(m_importFilesAction);
    bar->addAction(m_refreshAction);
    bar->addSeparator();

    bar->addWidget(new QLabel(tr(" Search "), bar));
    m_search = new QLineEdit(bar);
    m_search->setPlaceholderText(tr("Name substring…"));
    m_search->setClearButtonEnabled(true);
    m_search->setFixedWidth(260);
    bar->addWidget(m_search);

    bar->addWidget(new QLabel(tr(" Platform "), bar));
    m_platformBox = new QComboBox(bar);
    m_platformBox->setMinimumWidth(170);
    bar->addWidget(m_platformBox);

    bar->addWidget(new QLabel(tr(" Sort "), bar));
    m_sortBox = new QComboBox(bar);
    m_sortBox->addItem(tr("Name"), QStringLiteral("name"));
    m_sortBox->addItem(tr("Rating"), QStringLiteral("rating"));
    m_sortBox->addItem(tr("Year"), QStringLiteral("year"));
    m_sortBox->addItem(tr("Disc Count"), QStringLiteral("discs"));
    bar->addWidget(m_sortBox);

    m_descCheck = new QCheckBox(tr("Descending"), bar);
    bar->addWidget(m_descCheck);

    /* 关键字输入停顿 200 ms 后再查，避免每敲一个字都跑一次 SQL */
    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(200);
    connect(m_searchTimer, &QTimer::timeout, this, [this]() {
        m_model->setKeyword(m_search->text().trimmed());
        updateStatus();
    });
    connect(m_search, &QLineEdit::textChanged, this,
            [this](const QString &) { m_searchTimer->start(); });
    connect(m_search, &QLineEdit::returnPressed, this, [this]() {
        m_searchTimer->stop();
        m_model->setKeyword(m_search->text().trimmed());
        updateStatus();
    });

    connect(m_platformBox, &QComboBox::currentIndexChanged, this, [this](int) {
        m_model->setPlatform(m_platformBox->currentData().toString());
        updateStatus();
    });
    connect(m_sortBox, &QComboBox::currentIndexChanged, this, [this](int) {
        m_model->setSort(m_sortBox->currentData().toString(), m_descCheck->isChecked());
        updateStatus();
    });
    connect(m_descCheck, &QCheckBox::toggled, this, [this](bool) {
        m_model->setSort(m_sortBox->currentData().toString(), m_descCheck->isChecked());
        updateStatus();
    });
}

void MainWindow::refreshPlatforms()
{
    if (m_platformBox == nullptr)
        return;

    const QString current = m_platformBox->currentData().toString();
    m_platformBox->blockSignals(true);
    m_platformBox->clear();
    m_platformBox->addItem(tr("All Platforms"), QString());

    RhErr err = RH_OK;
    GPtrArray *stats = m_store != nullptr ? store_stats_by_platform(m_store, &err) : nullptr;
    if (stats != nullptr) {
        for (guint i = 0; i < stats->len; i++) {
            const RhPlatformStats *item =
                static_cast<const RhPlatformStats *>(g_ptr_array_index(stats, i));
            m_platformBox->addItem(
                QStringLiteral("%1 (%2)").arg(QString::fromUtf8(item->platform))
                    .arg(item->games),
                QString::fromUtf8(item->platform));
        }
        g_ptr_array_unref(stats);
    }

    const int index = m_platformBox->findData(current);
    m_platformBox->setCurrentIndex(index < 0 ? 0 : index);
    m_platformBox->blockSignals(false);
}

void MainWindow::updateStatus()
{
    if (m_statusLabel == nullptr || m_model == nullptr)
        return;
    if (m_store == nullptr) {
        m_statusLabel->setText(
            tr("No library open — use Manage Games ▸ Switch Library Directory to choose a library folder."));
        return;
    }
    m_statusLabel->setText(
        tr("%1 entries · %2 loaded").arg(m_model->total()).arg(m_model->rowCount()));
}

void MainWindow::openCurrentDetail()
{
    if (m_store == nullptr)
        return;
    const QModelIndex current = m_table->currentIndex();
    if (!current.isValid())
        return;
    const RhGame *game = m_model->gameAt(current.row());
    if (game == nullptr || game->id == nullptr)
        return;

    DetailWindow window(m_store, m_root, QString::fromUtf8(game->id), this);
    window.exec();
    /* 详情页可删除/重命名文件，空游戏会被清理，返回后刷新列表。 */
    m_model->reload();
}

void MainWindow::deleteCurrentGame()
{
    if (m_store == nullptr || m_readOnly)
        return;
    const QModelIndex current = m_table->currentIndex();
    if (!current.isValid())
        return;
    const RhGame *game = m_model->gameAt(current.row());
    if (game == nullptr || game->id == nullptr)
        return;

    const QString name = QString::fromUtf8(game->name != nullptr ? game->name : "");
    if (QMessageBox::question(
            this, tr("Delete Game"),
            tr("Move “%1” and its files to the library's recycle bin? "
               "You can restore them later from Manage Games ▸ Recycle Bin.")
                .arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
        return;

    const QByteArray root = m_root.toUtf8();
    const RhErr err = rh_trash_game(m_store, root.constData(), game->id, nullptr);
    if (err != RH_OK) {
        QMessageBox::warning(
            this, tr("Delete Failed"),
            tr("Error: %1").arg(QString::fromUtf8(rh_err_str(err))));
        return;
    }
    m_model->reload();
    refreshPlatforms();
    updateStatus();
}

void MainWindow::chooseAndImport()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Select Directory to Import"), importStartDir());
    if (dir.isEmpty())
        return;
    rememberImportSource(dir);
    startImport(QStringList{dir});
}

QString MainWindow::importStartDir() const
{
    /* 优先用上次导入的来源目录；没有则用库根的上级目录（不会在自己库里面
     * 挑源文件），再没有就回退到文档目录。 */
    QSettings settings;
    const QString last = settings.value(QStringLiteral("import/lastSource")).toString();
    if (!last.isEmpty() && QFileInfo(last).isDir())
        return last;
    if (!m_root.isEmpty() && QFileInfo(m_root).isDir()) {
        const QString parent = QFileInfo(m_root).absolutePath();
        if (!parent.isEmpty() && parent != m_root)
            return parent;
        return m_root;
    }
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
}

void MainWindow::rememberImportSource(const QString &path)
{
    if (path.isEmpty())
        return;
    const QFileInfo info(path);
    const QString dir = info.isDir() ? path : info.absolutePath();
    if (dir.isEmpty())
        return;
    QSettings settings;
    settings.setValue(QStringLiteral("import/lastSource"), dir);
}

void MainWindow::chooseAndImportFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Select Files to Import"), importStartDir(),
        tr("ROM files (*.nes *.sfc *.smc *.gb *.gbc *.gba *.md *.gen *.sms "
           "*.gg *.pce *.a26 *.z64 *.n64 *.nds *.3ds *.iso *.bin *.cue *.chd "
           "*.zip *.7z *.rar);;All files (*)"));
    if (files.isEmpty())
        return;
    rememberImportSource(files.first());
    startImport(files);
}

void MainWindow::openImportDirectories(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    startImport(paths);
}

void MainWindow::activateFromSecondInstance(const QStringList &arguments)
{
    showNormal();
    raise();
    activateWindow();

    QStringList dirs;
    for (const QString &argument : arguments) {
        const QFileInfo info(argument);
        if (info.isDir())
            dirs.append(info.absoluteFilePath());
    }
    dirs.removeDuplicates();
    if (!dirs.isEmpty())
        startImport(dirs);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (m_store == nullptr || m_readOnly || event->mimeData() == nullptr)
        return;
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            event->acceptProposedAction();
            return;
        }
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    if (m_store == nullptr || m_readOnly || event->mimeData() == nullptr)
        return;

    QStringList dirs;
    for (const QUrl &url : event->mimeData()->urls()) {
        if (!url.isLocalFile())
            continue;
        const QFileInfo info(url.toLocalFile());
        if (info.isDir())
            dirs.append(info.absoluteFilePath());
        else if (info.isFile())
            dirs.append(info.absolutePath());
    }
    dirs.removeDuplicates();
    if (!dirs.isEmpty()) {
        statusBar()->showMessage(
            tr("Dropped items are scanned by their containing directories: %1 source directories")
                .arg(dirs.size()),
            5000);
        startImport(dirs);
    }
    event->acceptProposedAction();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_importing) {
        QMessageBox::information(
            this, tr("Import in Progress"),
            tr("Wait for the import to finish or cancel it before closing the window."));
        event->ignore();
        return;
    }
    event->accept();
}

static QString choosePatchTarget(QWidget *parent, const GPtrArray *games,
                                 const QString &entryName, const QString &source)
{
    if (games == nullptr || games->len == 0)
        return QString();

    QDialog dialog(parent);
    dialog.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Assign Patch-Only Archive to Game"));
    dialog.resize(560, 220);
    QVBoxLayout *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(
        QCoreApplication::translate(
            "MainWindow",
            "Patch archive: %1\nSource directory: %2\nSelect an existing game to which the patches will be added.")
            .arg(entryName, QDir::toNativeSeparators(source)), &dialog));

    QLineEdit *search = new QLineEdit(&dialog);
    search->setPlaceholderText(
        QCoreApplication::translate("MainWindow", "Filter by game name, platform, or directory"));
    layout->addWidget(search);
    QComboBox *choices = new QComboBox(&dialog);
    layout->addWidget(choices);

    QDialogButtonBox *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(
        QCoreApplication::translate("MainWindow", "Assign to This Game"));
    buttons->button(QDialogButtonBox::Cancel)->setText(
        QCoreApplication::translate("MainWindow", "Do Not Assign"));
    layout->addWidget(buttons);

    const auto refill = [games, choices, buttons, search]() {
        choices->clear();
        const QString keyword = search->text().trimmed();
        for (guint i = 0; i < games->len; i++) {
            const RhGame *game = static_cast<const RhGame *>(g_ptr_array_index(games, i));
            const QString name = QString::fromUtf8(game->name);
            const QString platform = QString::fromUtf8(game->platform);
            const QString dir = QString::fromUtf8(game->dir_path);
            if (!keyword.isEmpty() && !name.contains(keyword, Qt::CaseInsensitive)
                && !platform.contains(keyword, Qt::CaseInsensitive)
                && !dir.contains(keyword, Qt::CaseInsensitive))
                continue;
            choices->addItem(QStringLiteral("%1 [%2] — %3").arg(name, platform, dir),
                             QString::fromUtf8(game->id));
        }
        buttons->button(QDialogButtonBox::Ok)->setEnabled(choices->count() > 0);
    };
    QObject::connect(search, &QLineEdit::textChanged, &dialog, refill);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    refill();

    return dialog.exec() == QDialog::Accepted ? choices->currentData().toString()
                                              : QString();
}

/* R9：单独出现的补丁/媒体/.pkg 的判定结果。 */
struct AttachmentDecision {
    bool aborted = false;
    RhAttachKind kind = RH_ATTACH_NONE; /* NONE 表示“游戏本体” */
    QString mediaKind;
    QString gameId;
    QString newName;
    QString platform;
};

/*
 * 先问这个文件是游戏本体还是补丁/媒体；选附属物时再定归属：
 * 归入已有游戏，或空 ROM 新建条目（名字默认取文件名主名）。
 */
static AttachmentDecision askAttachmentDecision(QWidget *parent,
                                                const QString &fileName,
                                                const QString &source,
                                                const GPtrArray *games,
                                                const RhPlatformRules *rules,
                                                RhAttachKind suggested,
                                                const QString &suggestedMediaKind)
{
    AttachmentDecision decision;

    QDialog dialog(parent);
    dialog.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Game or Attachment"));
    dialog.resize(620, 460);

    QVBoxLayout *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(
        QCoreApplication::translate(
            "MainWindow",
            "File: %1\nSource directory: %2\n"
            "This file may be a game ROM, or a patch/media file belonging to a game.")
            .arg(fileName, QDir::toNativeSeparators(source)), &dialog));

    QRadioButton *asGame = new QRadioButton(
        QCoreApplication::translate("MainWindow", "This is a game (ROM)"), &dialog);
    QRadioButton *asAttach = new QRadioButton(
        QCoreApplication::translate("MainWindow", "This is a patch or media file"),
        &dialog);
    layout->addWidget(asGame);
    layout->addWidget(asAttach);
    (suggested == RH_ATTACH_NONE ? asGame : asAttach)->setChecked(true);

    QHBoxLayout *kindRow = new QHBoxLayout;
    kindRow->addWidget(new QLabel(
        QCoreApplication::translate("MainWindow", "Type:"), &dialog));
    QComboBox *kindBox = new QComboBox(&dialog);
    kindBox->addItem(QCoreApplication::translate("MainWindow", "Patch (patcher/)"),
                     QStringLiteral("patch"));
    for (gsize i = 0; i < G_N_ELEMENTS(rh_media_kind_names); i++) {
        const gchar *kind = rh_media_kind_names[i];
        if (g_strcmp0(kind, "patcher") == 0)
            continue;
        const gchar *dir = rh_platform_media_dir(rules, kind);
        kindBox->addItem(QString::fromUtf8(dir != nullptr ? dir : kind),
                         QString::fromUtf8(kind));
    }
    if (!suggestedMediaKind.isEmpty()) {
        const int index = kindBox->findData(suggestedMediaKind);
        if (index > 0)
            kindBox->setCurrentIndex(index);
    }
    kindRow->addWidget(kindBox, 1);
    layout->addLayout(kindRow);

    QGroupBox *targetBox = new QGroupBox(
        QCoreApplication::translate("MainWindow", "The attachment belongs to"),
        &dialog);
    QVBoxLayout *targetLayout = new QVBoxLayout(targetBox);
    QRadioButton *toExisting = new QRadioButton(
        QCoreApplication::translate("MainWindow", "An existing game"), targetBox);
    targetLayout->addWidget(toExisting);
    QLineEdit *search = new QLineEdit(targetBox);
    search->setPlaceholderText(QCoreApplication::translate(
        "MainWindow", "Filter by game name, platform, or directory"));
    targetLayout->addWidget(search);
    QComboBox *gameBox = new QComboBox(targetBox);
    targetLayout->addWidget(gameBox);

    QRadioButton *toNew = new QRadioButton(
        QCoreApplication::translate(
            "MainWindow", "A new entry without ROM (add the ROM later)"),
        targetBox);
    targetLayout->addWidget(toNew);
    QHBoxLayout *nameRow = new QHBoxLayout;
    nameRow->addWidget(new QLabel(
        QCoreApplication::translate("MainWindow", "Game name:"), targetBox));
    QLineEdit *nameEdit = new QLineEdit(targetBox);
    nameEdit->setText(QFileInfo(fileName).completeBaseName());
    nameRow->addWidget(nameEdit, 1);
    nameRow->addWidget(new QLabel(
        QCoreApplication::translate("MainWindow", "Platform:"), targetBox));
    QComboBox *platformBox = new QComboBox(targetBox);
    const GPtrArray *all = rh_platform_all(rules);
    for (guint i = 0; i < all->len; i++) {
        const RhPlatform *platform =
            static_cast<const RhPlatform *>(g_ptr_array_index(all, i));
        platformBox->addItem(QString::fromUtf8(platform->id),
                             QString::fromUtf8(platform->id));
    }
    nameRow->addWidget(platformBox, 1);
    targetLayout->addLayout(nameRow);
    layout->addWidget(targetBox);

    QDialogButtonBox *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    /* 标准按钮文案来自 qtbase 自带翻译，只装运行库时是英文；统一用本应用的译名。 */
    rh_ui::localizeStandardButtons(buttons);
    layout->addWidget(buttons);

    /* 已有游戏按文件名相似度排序，最像的排前面。 */
    struct GameItem {
        int score;
        QString label;
        QString id;
    };
    QVector<GameItem> items;
    const QByteArray stemUtf8 =
        QFileInfo(fileName).completeBaseName().toUtf8();
    if (games != nullptr) {
        for (guint i = 0; i < games->len; i++) {
            const RhGame *game =
                static_cast<const RhGame *>(g_ptr_array_index(games, i));
            const int score = rh_str_similarity(
                stemUtf8.constData(), game->name != nullptr ? game->name : "");
            items.append({score,
                          QCoreApplication::translate(
                              "MainWindow", "%1 [%2] — %3 (filename similarity %4%)")
                              .arg(QString::fromUtf8(game->name),
                                   QString::fromUtf8(game->platform),
                                   QString::fromUtf8(game->dir_path))
                              .arg(score),
                          QString::fromUtf8(game->id)});
        }
        std::sort(items.begin(), items.end(),
                  [](const GameItem &a, const GameItem &b) {
                      return a.score > b.score;
                  });
    }

    const auto refill = [&items, gameBox, search]() {
        gameBox->clear();
        const QString keyword = search->text().trimmed();
        for (const GameItem &item : items) {
            if (!keyword.isEmpty()
                && !item.label.contains(keyword, Qt::CaseInsensitive))
                continue;
            gameBox->addItem(item.label, item.id);
        }
    };

    QObject::connect(search, &QLineEdit::textChanged, &dialog, refill);
    refill();

    const auto sync = [=]() {
        const bool attach = asAttach->isChecked();
        kindBox->setEnabled(attach);
        targetBox->setEnabled(attach);
        const bool existing = attach && toExisting->isChecked();
        search->setEnabled(existing);
        gameBox->setEnabled(existing);
        const bool create = attach && toNew->isChecked();
        nameEdit->setEnabled(create);
        platformBox->setEnabled(create);
        buttons->button(QDialogButtonBox::Ok)
            ->setEnabled(!attach
                         || (existing ? gameBox->count() > 0
                                      : platformBox->count() > 0
                                            && !nameEdit->text().trimmed().isEmpty()));
    };
    QObject::connect(asGame, &QRadioButton::toggled, &dialog, sync);
    QObject::connect(asAttach, &QRadioButton::toggled, &dialog, sync);
    QObject::connect(toExisting, &QRadioButton::toggled, &dialog, sync);
    QObject::connect(toNew, &QRadioButton::toggled, &dialog, sync);
    QObject::connect(nameEdit, &QLineEdit::textChanged, &dialog, sync);
    (items.isEmpty() ? toNew : toExisting)->setChecked(true);
    sync();

    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) {
        decision.aborted = true;
        return decision;
    }

    if (!asAttach->isChecked())
        return decision;

    decision.kind = kindBox->currentData().toString() == QLatin1String("patch")
        ? RH_ATTACH_PATCH : RH_ATTACH_MEDIA;
    if (decision.kind == RH_ATTACH_MEDIA)
        decision.mediaKind = kindBox->currentData().toString();
    if (toExisting->isChecked()) {
        decision.gameId = gameBox->currentData().toString();
    } else {
        decision.newName = nameEdit->text().trimmed();
        decision.platform = platformBox->currentData().toString();
    }
    return decision;
}

void MainWindow::startImport(const QStringList &directories)
{
    if (m_store == nullptr) {
        QMessageBox::warning(this, tr("Import"),
                             tr("Open a library before importing."));
        return;
    }
    if (m_readOnly) {
        QMessageBox::warning(this, tr("Read-Only Library"),
                             tr("The current library is open in read-only mode; importing is unavailable."));
        return;
    }
    if (m_importing) {
        QMessageBox::information(this, tr("Import"),
                                 tr("An import task is already in progress."));
        return;
    }
    if (m_rules == nullptr) {
        QMessageBox::warning(this, tr("Import"),
                             tr("Platform rules are not loaded; importing is unavailable."));
        return;
    }

    QStringList dirs;
    QHash<QString, QStringList> files;
    for (const QString &path : directories) {
        QFileInfo info(path);
        if (info.isDir()) {
            const QString dir = info.absoluteFilePath();
            if (QFileInfo(dir).isDir() && !dirs.contains(dir))
                dirs.append(dir);
        } else {
            const QString dir = info.absolutePath();
            if (!QFileInfo(dir).isDir())
                continue;
            if (!dirs.contains(dir))
                dirs.append(dir);
            files[dir].append(info.fileName());
        }
    }
    if (dirs.isEmpty())
        return;

    m_importing = true;

    ImportScanThread *scan = new ImportScanThread(m_rules, m_root, dirs, files, this);

    QProgressDialog *pulse = new QProgressDialog(
        tr("Prescanning source directories…"), QString(), 0, 0, this);
    pulse->setWindowTitle(tr("Import"));
    pulse->setWindowModality(Qt::WindowModal);
    pulse->setMinimumDuration(0);
    pulse->setAutoClose(false);
    pulse->setAutoReset(false);
    pulse->setCancelButton(nullptr);
    /* 固定尺寸：标签里的目录名长短不应改变对话框大小 */
    pulse->setFixedSize(560, 170);
    pulse->show();

    connect(scan, &ImportScanThread::scanned, pulse,
            [this, pulse](int done, int total, const QString &source) {
                pulse->setLabelText(
                    tr("Prescanning (%1/%2): %3")
                        .arg(done).arg(total)
                        .arg(QDir::toNativeSeparators(source)));
            });

    connect(scan, &QThread::finished, this, [this, scan, pulse]() {
        pulse->close();
        pulse->deleteLater();

        QVector<ImportSourcePlan> results = scan->results;
        scan->results.clear();
        scan->deleteLater();

        QVector<RhImportPlan *> plans;
        QStringList sources;
        QStringList errors;

        int entries = 0;
        int mediaCount = 0;
        int patchCount = 0;
        int ambiguousEntries = 0;
        int attachmentFiles = 0;
        int emptyRomGames = 0;
        guint filesScanned = 0;
        guint skippedUnknown = 0;
        guint pendingAttachments = 0;
        guint patchArchives = 0;
        guint unassignedPatchArchives = 0;
        guint guessedNames = 0;
        guint escapedNames = 0;
        /* 每个条目的“名称 [平台]”清单，追加到确认框详情，让用户能看到
         * 平台识别结果（不只是聚合计数）。 */
        QString entriesText;

        for (const ImportSourcePlan &result : results) {
            if (!result.error.isEmpty())
                errors.append(tr("%1: %2").arg(
                    QDir::toNativeSeparators(result.source), result.error));
            if (result.plan == nullptr)
                continue;

            plans.append(result.plan);
            sources.append(result.source);

            entries += static_cast<int>(result.plan->entries->len);
            filesScanned += result.plan->files_scanned;
            skippedUnknown += result.plan->skipped_unknown;
            pendingAttachments += result.plan->pending_attachments;
            patchArchives += result.plan->skipped_patch_archives;
            guessedNames += result.plan->guessed_names;
            escapedNames += result.plan->escaped_names;
        }

        GPtrArray *patchTargets = nullptr;
        if (patchArchives > 0 || pendingAttachments > 0) {
            RhGameFilter filter = {0};
            filter.order_by = "name";
            filter.limit = -1;
            RhErr targetErr = RH_OK;
            patchTargets = store_games_list(m_store, &filter, &targetErr);
            if (targetErr != RH_OK)
                errors.append(tr("Failed to read the game list for patch assignment: %1")
                                  .arg(QString::fromUtf8(rh_err_str(targetErr))));
            if (patchTargets != nullptr && patchTargets->len == 0)
                QMessageBox::information(
                    this, tr("Patch-Only Archive Assignment"),
                    tr("Patch-only archives can only be assigned to existing games; the current library is empty, so these archives will be skipped."));
        }

        /* 所有平台和归属询问都集中在主线程；执行线程保持零交互。 */
        const QByteArray rootUtf8 = m_root.toUtf8();
        for (const ImportSourcePlan &result : results) {
            if (result.plan == nullptr)
                continue;

            for (guint i = 0; i < result.plan->entries->len; i++) {
                RhImportPlanEntry *entry = static_cast<RhImportPlanEntry *>(
                    g_ptr_array_index(result.plan->entries, i));

                if (entry->needs_attach_decision) {
                    const QString fileName = QString::fromUtf8(
                        entry->roms->len > 0
                            ? static_cast<const gchar *>(
                                  g_ptr_array_index(entry->roms, 0))
                            : entry->name);
                    RhAttachKind suggested = RH_ATTACH_NONE;
                    if (entry->attach_media_kind != nullptr) {
                        suggested = RH_ATTACH_MEDIA;
                    } else if (entry->roms->len > 0) {
                        RhClassifyResult *classified = rh_classify_file(
                            m_rules,
                            static_cast<const gchar *>(
                                g_ptr_array_index(entry->roms, 0)));
                        if (classified->kind == RH_CLASSIFY_PATCH)
                            suggested = RH_ATTACH_PATCH;
                        rh_classify_result_free(classified);
                    }

                    const AttachmentDecision decision = askAttachmentDecision(
                        this, fileName, result.source, patchTargets, m_rules,
                        suggested,
                        entry->attach_media_kind != nullptr
                            ? QString::fromUtf8(entry->attach_media_kind)
                            : QString());
                    if (decision.aborted) {
                        if (patchTargets != nullptr)
                            g_ptr_array_unref(patchTargets);
                        rh_import_plans_free(plans);
                        m_importing = false;
                        return;
                    }

                    if (decision.kind == RH_ATTACH_NONE) {
                        rh_import_entry_set_game(entry);
                    } else {
                        const QByteArray mediaUtf8 = decision.mediaKind.toUtf8();
                        const gboolean converted = rh_import_entry_set_attachment(
                            entry, m_rules, decision.kind,
                            decision.kind == RH_ATTACH_MEDIA
                                ? mediaUtf8.constData() : nullptr);
                        if (converted) {
                            if (!decision.gameId.isEmpty()) {
                                const QByteArray idUtf8 = decision.gameId.toUtf8();
                                rh_import_entry_assign_attachment_game(
                                    entry, m_store, idUtf8.constData());
                            } else {
                                const QByteArray nameUtf8 =
                                    decision.newName.toUtf8();
                                const QByteArray platUtf8 =
                                    decision.platform.toUtf8();
                                rh_import_entry_assign_new_game(
                                    entry, nameUtf8.constData(),
                                    platUtf8.constData(),
                                    rootUtf8.constData());
                                emptyRomGames++;
                            }
                            attachmentFiles++;
                        } else {
                            /* 判定失败时退回游戏本体，条目仍可走既有流程 */
                            rh_import_entry_set_game(entry);
                        }
                    }
                }

                if (entry->is_patch_bundle) {
                    const QString gameId = choosePatchTarget(
                        this, patchTargets, QString::fromUtf8(entry->name), result.source);
                    if (!gameId.isEmpty()) {
                        const QByteArray idUtf8 = gameId.toUtf8();
                        rh_import_entry_assign_patch_target(entry, m_store,
                                                            idUtf8.constData());
                    }
                } else if (entry->attach_kind == RH_ATTACH_NONE
                           && entry->roms->len > 0
                           && entry->platform == nullptr) {
                    /* 压缩包的平台候选来自包内条目（预扫描时已记录）；只有确实
                     * 没有内容候选时才退回按外层后缀、再退回全部平台。 */
                    GPtrArray *contentMatches = nullptr;
                    if (entry->platform_candidates != nullptr
                        && entry->platform_candidates->len > 0) {
                        contentMatches = g_ptr_array_new();
                        for (guint c = 0; c < entry->platform_candidates->len; c++) {
                            RhPlatform *platform = rh_platform_by_id(
                                m_rules,
                                static_cast<const gchar *>(g_ptr_array_index(
                                    entry->platform_candidates, c)));
                            if (platform != nullptr)
                                g_ptr_array_add(contentMatches, platform);
                        }
                        if (contentMatches->len == 0) {
                            g_ptr_array_free(contentMatches, TRUE);
                            contentMatches = nullptr;
                        }
                    }
                    GPtrArray *found = nullptr;
                    if (contentMatches == nullptr && entry->roms->len > 0) {
                        found = rh_platform_candidates_for_file(
                            m_rules,
                            static_cast<const gchar *>(
                                g_ptr_array_index(entry->roms, 0)));
                    }
                    const GPtrArray *platforms =
                        contentMatches != nullptr ? contentMatches
                        : (found != nullptr && found->len > 0
                               ? found : rh_platform_all(m_rules));

                    if (platforms->len > 0) {
                        QStringList choices{tr("Unspecified (skipped during execution)")};
                        for (guint p = 0; p < platforms->len; p++) {
                            const RhPlatform *platform = static_cast<const RhPlatform *>(
                                g_ptr_array_index(platforms, p));
                            choices.append(QString::fromUtf8(platform->id));
                        }

                        bool ok = false;
                        /* 单文件条目显示带后缀的文件名；多碟/多文件条目先给组名，
                         * 换行缩进列出各文件（含后缀），便于判断平台。 */
                        QString dialogName;
                        if (entry->roms->len == 1) {
                            dialogName = QString::fromUtf8(static_cast<const gchar *>(
                                g_ptr_array_index(entry->roms, 0)));
                        } else {
                            dialogName = QString::fromUtf8(entry->name);
                            const guint shown = MIN(entry->roms->len, 8u);
                            for (guint r = 0; r < shown; r++) {
                                dialogName += QStringLiteral("\n    ");
                                dialogName += QString::fromUtf8(
                                    static_cast<const gchar *>(
                                        g_ptr_array_index(entry->roms, r)));
                            }
                            if (entry->roms->len > shown)
                                dialogName += QStringLiteral("\n    …");
                        }
                        const QString picked = QInputDialog::getItem(
                            this, tr("Select Platform"),
                            tr("Entry: %1\nSource directory: %2\n"
                               "Select a platform; unspecified entries will be skipped during execution.")
                                .arg(dialogName,
                                     QDir::toNativeSeparators(result.source)),
                            choices, 0, false, &ok);
                        const int choice = choices.indexOf(picked);
                        if (ok && choice > 0) {
                            const RhPlatform *platform = static_cast<const RhPlatform *>(
                                g_ptr_array_index(platforms, choice - 1));
                            rh_import_entry_assign_platform(entry, platform->id,
                                                            rootUtf8.constData());
                        }
                    }
                    if (found != nullptr)
                        g_ptr_array_free(found, TRUE);
                    if (contentMatches != nullptr)
                        g_ptr_array_free(contentMatches, TRUE);
                }

                mediaCount += static_cast<int>(entry->media->len);
                patchCount += static_cast<int>(entry->patches->len);
                if (entry->is_patch_bundle) {
                    if (entry->target_game_id == nullptr)
                        unassignedPatchArchives++;
                } else if (entry->needs_attach_decision) {
                    ambiguousEntries++;
                } else if (entry->platform == nullptr) {
                    ambiguousEntries++;
                }
                const QString entryName = QString::fromUtf8(
                    entry->name != nullptr ? entry->name : "(null)");
                /* 单 ROM 条目显示带后缀的原文件名；多碟显示组名与文件数。 */
                const QString entryPlat = entry->platform != nullptr
                    ? QString::fromUtf8(entry->platform)
                    : tr("unspecified");
                if (entry->attach_kind != RH_ATTACH_NONE && entry->roms->len > 0) {
                    /* 附件：文件名 → 类型 → 目标游戏目录 */
                    const QString fileName = QString::fromUtf8(
                        static_cast<const gchar *>(
                            g_ptr_array_index(entry->roms, 0)));
                    const QString kind = entry->attach_kind == RH_ATTACH_PATCH
                        ? tr("patch")
                        : QString::fromUtf8(entry->attach_media_kind != nullptr
                                                ? entry->attach_media_kind
                                                : "");
                    entriesText += QStringLiteral("  %1  → %2 → %3\n")
                                       .arg(fileName, kind,
                                            QString::fromUtf8(
                                                entry->game_dir != nullptr
                                                    ? entry->game_dir
                                                    : ""));
                } else if (entry->roms->len == 1) {
                    entriesText += QStringLiteral("  %1  [%2]\n")
                                       .arg(QString::fromUtf8(
                                                static_cast<const gchar *>(
                                                    g_ptr_array_index(entry->roms, 0))),
                                            entryPlat);
                } else {
                    /* 多文件条目：先给组名，换行缩进列出每个文件（含后缀） */
                    entriesText += QStringLiteral("  %1  [%2]\n")
                                       .arg(entryName, entryPlat);
                    const guint shown = MIN(entry->roms->len, 8u);
                    for (guint r = 0; r < shown; r++) {
                        entriesText += QStringLiteral("      %1\n")
                                           .arg(QString::fromUtf8(
                                               static_cast<const gchar *>(
                                                   g_ptr_array_index(entry->roms, r))));
                    }
                    if (entry->roms->len > shown)
                        entriesText += QStringLiteral("      …\n");
                }
            }
        }
        if (patchTargets != nullptr)
            g_ptr_array_unref(patchTargets);

        /* 平台已确定后再查重；只有用户确认处置后才进入执行阶段。
         * 查重要对每个文件算 SHA1，用可取消的进度条给出反馈。 */
        int dupTotal = 0;
        for (RhImportPlan *plan : plans)
            dupTotal += countDupCandidates(plan);

        QProgressDialog dupProgress(tr("Checking for duplicate files…"),
                                    tr("Cancel"), 0,
                                    dupTotal > 0 ? dupTotal : 1, this);
        dupProgress.setWindowTitle(tr("Import"));
        dupProgress.setWindowModality(Qt::WindowModal);
        dupProgress.setMinimumDuration(0);
        dupProgress.setAutoClose(false);
        dupProgress.setAutoReset(false);
        dupProgress.setFixedSize(560, 170);
        dupProgress.setValue(0);
        dupProgress.show();

        DupProgressCtx dupCtx{&dupProgress, 0, dupTotal};
        int duplicateCount = 0;
        bool dupCancelled = false;
        for (RhImportPlan *plan : plans) {
            RhErr dupErr = RH_OK;
            const RhErr dupRc = rh_import_plan_detect_duplicates_full(
                plan, m_store, rootUtf8.constData(), m_rules,
                dupProgressCallback, &dupCtx, &dupErr);
            dupCtx.base += countDupCandidates(plan);
            if (dupRc == RH_ERR_CANCELLED) {
                dupCancelled = true;
                break;
            }
            if (dupErr != RH_OK) {
                errors.append(tr("Failed to check duplicates: %1")
                                  .arg(QString::fromUtf8(rh_err_str(dupErr))));
            }
            duplicateCount += countImportDuplicates(plan);
        }
        dupProgress.close();
        if (dupCancelled) {
            rh_import_plans_free(plans);
            m_importing = false;
            return;
        }
        if (duplicateCount > 0) {
            ImportDupsDialog duplicates(plans, this);
            if (duplicates.exec() != QDialog::Accepted) {
                rh_import_plans_free(plans);
                m_importing = false;
                return;
            }
            duplicates.applyDecisions();
        }

        /* 目标目录已有同名文件：只统计未被查重处置的，稍后在确认框里一并选择
         * 处理方式，不再单独弹一个对话框。 */
        QApplication::setOverrideCursor(Qt::WaitCursor);
        int collisionFiles = 0;
        QStringList collisionPaths;
        for (RhImportPlan *plan : plans) {
            rh_import_plan_detect_collisions(plan, rootUtf8.constData());
            for (guint i = 0; i < plan->entries->len; i++) {
                RhImportPlanEntry *entry =
                    static_cast<RhImportPlanEntry *>(
                        g_ptr_array_index(plan->entries, i));
                if (entry->collisions == nullptr)
                    continue;
                for (guint c = 0; c < entry->collisions->len; c++) {
                    const QString name = QString::fromUtf8(
                        static_cast<const gchar *>(
                            g_ptr_array_index(entry->collisions, c)));
                    collisionFiles++;
                    collisionPaths.append(
                        QStringLiteral("%1/%2")
                            .arg(QString::fromUtf8(
                                     entry->game_dir != nullptr
                                         ? entry->game_dir : ""),
                                 name));
                }
            }
        }
        collisionPaths.removeDuplicates();
        QApplication::restoreOverrideCursor();

        /* 查重里选了“忽略”的条目在执行时整条跳过，不该算进待导入数量。 */
        int dupIgnoredEntries = 0;
        for (RhImportPlan *plan : plans) {
            for (guint i = 0; i < plan->entries->len; i++) {
                RhImportPlanEntry *entry =
                    static_cast<RhImportPlanEntry *>(
                        g_ptr_array_index(plan->entries, i));
                if (entry->dups == nullptr)
                    continue;
                guint ignored = 0;
                for (guint d = 0; d < entry->dups->len; d++) {
                    RhImportDup *dup =
                        static_cast<RhImportDup *>(g_ptr_array_index(entry->dups, d));
                    if (dup->action == RH_DUP_IGNORE)
                        ignored++;
                }
                if (ignored == entry->roms->len && entry->media->len == 0
                    && entry->patches->len == 0)
                    dupIgnoredEntries++;
            }
        }

        /* 附件内容重复：执行时整条跳过，不计入待导入数量。 */
        int attachDuplicates = 0;
        for (RhImportPlan *plan : plans) {
            for (guint i = 0; i < plan->entries->len; i++) {
                RhImportPlanEntry *entry =
                    static_cast<RhImportPlanEntry *>(
                        g_ptr_array_index(plan->entries, i));
                if (entry->attach_duplicate)
                    attachDuplicates++;
            }
        }

        /* 未指定平台或归属的条目执行时跳过，不计入确认数量。 */
        const int importable = entries - ambiguousEntries
                             - static_cast<int>(unassignedPatchArchives)
                             - dupIgnoredEntries - attachDuplicates;
        const int assignedPatchArchives = static_cast<int>(patchArchives)
                                        - static_cast<int>(unassignedPatchArchives);
        /* 附件条目（补丁 / 媒体）随附到已有游戏的，本身不新建游戏：旧算法
         * 把它们算进“新建游戏”，于是把 .pkg 补丁挂到已有游戏时，确认框仍
         * 写着“新建游戏 1”。这里单独列一类。 */
        const int attachedExisting =
            qMax(0, attachmentFiles - emptyRomGames - attachDuplicates);
        const int newGames = importable - assignedPatchArchives
                             - attachedExisting - emptyRomGames;

        const QString detailText =
            tr("Files scanned: %1\n"
               "Entries to import: %2 (new games %3, attachments %4, patch-only archives %5, empty-ROM entries %6)\n"
               "Media files: %7, patch files: %8, attachments %9\n"
               "Skipped: unknown types %10, undetermined game/attachment %11\n"
               "Patch-only archives: %12 total, unassigned %13 (skipped during execution)\n"
               "Encoding-guessed names: %14, escaped names: %15\n"
               "Skipped as duplicates: %16\n"
               "Duplicate attachments ignored: %17")
                .arg(filesScanned)
                .arg(importable)
                .arg(newGames)
                .arg(attachedExisting)
                .arg(assignedPatchArchives)
                .arg(emptyRomGames)
                .arg(mediaCount)
                .arg(patchCount)
                .arg(attachmentFiles)
                .arg(skippedUnknown)
                .arg(ambiguousEntries)
                .arg(patchArchives)
                .arg(unassignedPatchArchives)
                .arg(guessedNames)
                .arg(escapedNames)
                .arg(dupIgnoredEntries)
                .arg(attachDuplicates)
            + (entriesText.isEmpty()
                   ? QString()
                   : QStringLiteral("\n\n") + tr("Entries:") + QStringLiteral("\n")
                         + entriesText)
            + (collisionPaths.isEmpty()
                   ? QString()
                   : QStringLiteral("\n\n")
                         + tr("Existing files in target directories: %1")
                               .arg(collisionFiles));

        if (importable == 0) {
            rh_import_plans_free(plans);
            m_importing = false;

            ImportConfirmDialog box(
                tr("Import"),
                (entries == 0
                     ? tr("No entries can be imported.")
                     : tr("All %1 entries fail the import requirements and will be skipped during execution.")
                           .arg(entries))
                    + (attachDuplicates > 0
                           ? QStringLiteral("\n")
                                 + tr("%1 of them already exist in the library with identical content and are skipped as duplicates.")
                                       .arg(attachDuplicates)
                           : QString()),
                detailText
                    + (errors.isEmpty()
                           ? QString()
                           : QStringLiteral("\n\n") + tr("Errors:") + QStringLiteral("\n")
                                 + errors.join('\n')),
                false, QStringList(), this);
            box.exec();
            return;
        }

        ImportConfirmDialog confirm(
            tr("Confirm Import"),
            tr("%1 import entries will be processed (new games %2, attachments %3, patch-only archives %4, empty-ROM entries %5). Continue?")
                .arg(importable).arg(newGames).arg(attachedExisting)
                .arg(assignedPatchArchives).arg(emptyRomGames),
            errors.isEmpty()
                ? detailText
                : detailText + QStringLiteral("\n\n")
                      + tr("%1 source directories failed to scan; see details.")
                            .arg(errors.size()),
            true, collisionPaths, this);

        if (confirm.exec() != QDialog::Accepted) {
            rh_import_plans_free(plans);
            m_importing = false;
            return;
        }

        const int collisionAction = confirm.collisionAction();
        if (collisionAction >= 0) {
            for (RhImportPlan *plan : plans) {
                for (guint i = 0; i < plan->entries->len; i++) {
                    RhImportPlanEntry *entry =
                        static_cast<RhImportPlanEntry *>(
                            g_ptr_array_index(plan->entries, i));
                    if (entry->collisions != nullptr
                        && entry->collisions->len > 0)
                        entry->collision_action =
                            static_cast<RhImportCollisionAction>(collisionAction);
                }
            }
        }

        gint64 jobId = 0;
        RhErr jobErr = store_job_create(m_store, "import", entries, &jobId);
        if (jobErr != RH_OK)
            jobId = 0;

        ImportExecThread *exec = new ImportExecThread(
            m_rules, m_dbPath, m_root, sources, plans,
            jobId, true, true,
            confirm.datNamesChecked() ? RH_IMPORT_NAMES_DAT
                                      : RH_IMPORT_NAMES_ORIGINAL,
            this);

        QProgressDialog *progress = new QProgressDialog(
            tr("Importing…"), tr("Cancel"), 0, entries, this);
        progress->setWindowTitle(tr("Import"));
        progress->setWindowModality(Qt::WindowModal);
        progress->setMinimumDuration(0);
        progress->setAutoClose(false);
        progress->setAutoReset(false);
        progress->setFixedSize(560, 170);
        progress->setValue(0);
        progress->show();

        connect(exec, &ImportExecThread::progressChanged, progress,
                [this, progress](int done, int total, const QString &label) {
                    progress->setMaximum(total > 0 ? total : 1);
                    progress->setValue(done);
                    if (!label.isEmpty())
                        progress->setLabelText(tr("Importing: %1").arg(label));
                });
        connect(progress, &QProgressDialog::canceled, exec, [this, exec, progress]() {
            exec->cancel();
            progress->setLabelText(tr("Canceling…"));
            progress->setCancelButton(nullptr);
        });

        connect(exec, &QThread::finished, this, [this, exec, progress, jobId]() {
            progress->close();
            progress->deleteLater();

            const RhImportExecStats stats = exec->stats;
            const bool failed = exec->failed;
            const QString error = exec->error;
            exec->deleteLater();

            QString finishError;
            if (failed)
                finishError = error;
            else if (stats.cancelled)
                finishError = tr("User canceled");

            if (jobId > 0) {
                const QByteArray utf8 = finishError.toUtf8();
                store_job_finish(m_store, jobId,
                                 finishError.isEmpty() ? nullptr : utf8.constData());
            }

            m_importing = false;
            m_model->reload();
            refreshPlatforms();
            updateStatus();

            QString text = tr("Import finished: %1 succeeded, %2 skipped, %3 failed.")
                               .arg(stats.imported).arg(stats.skipped).arg(stats.failed);
            if (stats.cancelled)
                text = tr("Import canceled.") + text;
            else if (failed)
                text += tr("\nError: %1").arg(error);
            QMessageBox::information(this, tr("Import"), text);
        });

        exec->start();
    });

    scan->start();
}
