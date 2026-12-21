#include <QApplication>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QTranslator>
#include <QUrl>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "config-paths.h"
#include "core-bridge.h"
#include "dialog-buttons.h"
#include "rh-version.h"
#include "version-check.h"
#include "window-main.h"

#ifndef _WIN32
#include <unistd.h>
#endif

#ifndef RH_UPDATE_CHECK_URL
#define RH_UPDATE_CHECK_URL ""
#endif

namespace {

/*
 * 图标来自 Qt 资源（resources/resources.qrc 的 /icons 前缀）。
 * 逐尺寸加入 QIcon，避免依赖 QtSvg（§8.3 的依赖清单里没有它）。
 */
QIcon applicationIcon()
{
    QIcon icon;
    const int sizes[] = { 16, 32, 48, 256 };
    for (int size : sizes) {
        icon.addFile(QStringLiteral(":/icons/rom-hamster-%1.png").arg(size),
                     QSize(size, size));
    }
    return icon;
}

QString singleInstanceName()
{
    QString user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty())
        user = qEnvironmentVariable("USER");
    if (user.isEmpty())
        user = QStringLiteral("default");
    return QStringLiteral("rom-hamster-gui-%1").arg(user);
}

/*
 * Windows 的 GUI 子系统没有控制台，Qt 的 --version 会退化成消息框并阻塞；
 * 打包自检需要在无窗口、无交互的情况下拿到退出码，所以先直接输出。
 */
bool printVersionIfRequested(int argc, char *argv[])
{
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--version") == 0
            || std::strcmp(argv[i], "-v") == 0) {
            std::printf("%s %s\n", RH_PROJECT_NAME, RH_VERSION);
            return true;
        }
    }
    return false;
}

/*
 * GUI 翻译（§11）：.qm 由 CMake 的 lrelease 规则编进资源 :/i18n。
 * 加载失败（没有对应语言的 .qm，或构建时没装 lrelease）时保持源码字符串，
 * 不产生任何提示。
 */
void installTranslator(QApplication &app)
{
    QTranslator *translator = new QTranslator(&app);
    const QString locale = QLocale::system().name();
    const QStringList candidates = {
        locale,
        locale.section(QLatin1Char('_'), 0, 0),
    };
    for (const QString &name : candidates) {
        if (translator->load(QStringLiteral(":/i18n/rom-hamster_%1.qm").arg(name))) {
            app.installTranslator(translator);
            return;
        }
    }
    delete translator;
}

/*
 * AppImage 的应急 CLI 入口（§9.3）：rom-hamster.AppImage --cli … 交给同目录的
 * rom-hamster。图形会话损坏时仍能查库；找不到 CLI 时照常按 GUI 启动。
 */
#ifndef _WIN32
bool runCliFallback(int argc, char *argv[])
{
    if (argc < 2 || std::strcmp(argv[1], "--cli") != 0)
        return false;
    // QApplication 还没创建，不能问 applicationDirPath()；读 /proc/self/exe
    const QString self = QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath();
    const QString cli = QFileInfo(self).dir().filePath(QStringLiteral("rom-hamster"));
    if (self.isEmpty() || !QFileInfo::exists(cli))
        return false;

    std::vector<std::string> storage;
    storage.emplace_back(QFile::encodeName(cli).constData());
    for (int i = 2; i < argc; ++i)
        storage.emplace_back(argv[i]);
    std::vector<char *> args;
    for (std::string &item : storage)
        args.push_back(const_cast<char *>(item.c_str()));
    args.push_back(nullptr);

    execv(args[0], args.data());
    return false; // execv 失败：按 GUI 继续启动
}
#endif

} // namespace

int main(int argc, char *argv[])
{
#ifndef _WIN32
    if (runCliFallback(argc, argv))
        return 0;
#endif
    if (printVersionIfRequested(argc, argv))
        return 0;

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral(RH_PROJECT_NAME));
    QApplication::setApplicationDisplayName(QStringLiteral("rom-hamster"));
    QApplication::setApplicationVersion(QStringLiteral(RH_VERSION));
    QApplication::setOrganizationName(QStringLiteral("goddog312"));
    QApplication::setWindowIcon(applicationIcon());
    installTranslator(app);
    rh_ui::installMessageBoxButtonLocalizer(&app);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QCoreApplication::translate("rom-hamster", "ROM Library Manager"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption dbOption(
        {QStringLiteral("d"), QStringLiteral("db")},
        QCoreApplication::translate(
            "rom-hamster", "Database file (default: <library root>/romhamster.db)"),
        QStringLiteral("PATH"));
    QCommandLineOption rootOption(
        {QStringLiteral("r"), QStringLiteral("root")},
        QCoreApplication::translate("rom-hamster", "ROM library root directory"),
        QStringLiteral("DIR"));
    QCommandLineOption importOption(
        QStringLiteral("import"),
        QCoreApplication::translate("rom-hamster", "Import directory after startup"),
        QStringLiteral("DIR"));
    /* 截图模式：把主窗口渲染成 PNG 后退出。用于生成 AppStream 截图，
     * 在无显示环境（QT_QPA_PLATFORM=offscreen）里也能用。 */
    QCommandLineOption screenshotOption(
        QStringLiteral("screenshot"),
        QStringLiteral("Render the main window to PATH and exit"),
        QStringLiteral("PATH"));
    parser.addOption(dbOption);
    parser.addOption(rootOption);
    parser.addOption(importOption);
    parser.addOption(screenshotOption);
    parser.process(app);

    const QStringList positional = parser.positionalArguments();
    const QStringList importDirs =
        parser.values(importOption) + positional;

    /* --- 单实例：第二次启动只激活已有窗口并把参数转过去 --- */
    const QString serverName = singleInstanceName();
    QLocalSocket probe;
    probe.connectToServer(serverName);
    if (probe.waitForConnected(300)) {
        const QStringList forwarded =
            parser.values(importOption) + parser.positionalArguments();
        probe.write(forwarded.join(QLatin1Char('\n')).toUtf8());
        probe.flush();
        probe.waitForBytesWritten(500);
        probe.disconnectFromServer();
        return 0;
    }

    QLocalServer::removeServer(serverName);
    QLocalServer server;

    /* --- 库根目录：命令行 → 上次使用 → 主窗口显示后再询问 --- */
    QString root = parser.value(rootOption);
    QString db = parser.value(dbOption);
    QSettings settings;

    RhStore *store = nullptr;
    RhPlatformRules *rules = nullptr;
    RhCtx *ctx = rh_ctx_new();

    const auto loadPlatformRules = []() -> RhPlatformRules * {
        RhErr rulesErr = RH_OK;
        RhPlatformRules *loaded = nullptr;
        const QString rulesPath = guiActivePlatformsPath();
        if (!rulesPath.isEmpty()) {
            gchar *message = nullptr;
            loaded = rh_platform_rules_load(rulesPath.toUtf8().constData(), &rulesErr,
                                            &message);
            if (loaded == nullptr && message != nullptr)
                qWarning("platforms.conf: %s", message);
            g_free(message);
        } else {
            qWarning("platforms.conf not found; import is unavailable");
        }
        return loaded;
    };

    MainWindow window(nullptr, QString(), QString(), nullptr);
    /* 主窗口先显示，再打开库：否则「新建 ROM 库？」这类确认框会在空屏幕前
     * 先弹出来，用户看不到它的父窗口。 */
    window.show();
    QApplication::processEvents();

    /* 打开库并把结果交给主窗口；dbPath 为空表示用 <root>/romhamster.db。
     * persist 为真时把根目录记为“上次使用”（手动选择路径）。
     * confirmIfNew 为真时，若目标库里还没有 romhamster.db，会先弹确认框
     * 再新建空库（避免静默“丢数据”的错觉）。
     * 返回 false 有两种原因：真实打开失败（应终止），或用户在确认框选了“否”
     * （userDeclined 被置为 true）——后者不算错误，调用方应保留原库或落到
     * 空主窗口，而不是退出。注意“否”在关闭旧 store / 调用 window.openLibrary
     * 之前就返回，所以切换时拒绝会自动保留当前打开的库。 */
    const auto openLibrary = [&](const QString &libraryRoot,
                                 const QString &dbPath, bool persist,
                                 bool confirmIfNew, bool startupRemembered,
                                 bool *userDeclined = nullptr) -> bool {
        if (userDeclined != nullptr)
            *userDeclined = false;
        const QString newRoot = QDir::cleanPath(libraryRoot);
        if (!QFileInfo(newRoot).isDir() && !QDir().mkpath(newRoot)) {
            QMessageBox::critical(
                &window, QStringLiteral("rom-hamster"),
                QCoreApplication::translate("rom-hamster",
                                            "Unable to create library root directory: %1")
                    .arg(newRoot));
            return false;
        }
        const QString newDb = dbPath.isEmpty()
            ? QDir(newRoot).filePath(QStringLiteral("romhamster.db"))
            : dbPath;

        /* 库里没有 romhamster.db 时 store_open 会静默新建空库。“切换库目录”
         * 或“启动时自动打开上次目录”时先问一句，避免用户误删/误换目录后
         * 以为数据丢了。命令行 --db 或首启向导已说明过，不再二次确认。 */
        if (confirmIfNew && !QFile::exists(newDb)) {
            const QString prompt = startupRemembered
                ? QCoreApplication::translate(
                      "rom-hamster",
                      "%1 does not contain a ROM library (no romhamster.db).\n"
                      "This path is remembered from the last time the program ran.\n\n"
                      "Choose Yes to create a new empty library here, or No to choose "
                      "another directory.")
                : QCoreApplication::translate(
                      "rom-hamster",
                      "%1 does not contain a ROM library (no romhamster.db).\n\n"
                      "Choose Yes to create a new empty library here, or No to choose "
                      "another directory.");
            const auto answer = QMessageBox::question(
                &window,
                QCoreApplication::translate("rom-hamster", "Create New Library?"),
                prompt.arg(QDir::toNativeSeparators(newRoot)),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes);
            if (answer != QMessageBox::Yes) {
                if (userDeclined != nullptr)
                    *userDeclined = true;
                return false;
            }
        }

        RhErr openErr = RH_OK;
        RhStore *opened = store_open(newDb.toUtf8().constData(), &openErr);
        if (opened == nullptr) {
            QMessageBox::critical(
                &window, QCoreApplication::translate("rom-hamster", "Unable to Open Database"),
                QStringLiteral("%1\n%2").arg(QDir::toNativeSeparators(newDb),
                                             QString::fromUtf8(rh_err_str(openErr))));
            return false;
        }
        RhPlatformRules *loadedRules = loadPlatformRules();
        if (store != nullptr)
            store_close(store);
        if (rules != nullptr)
            rh_platform_rules_free(rules);
        store = opened;
        rules = loadedRules;
        root = newRoot;
        db = newDb;
        if (persist)
            settings.setValue(QStringLiteral("library/root"), root);
        rh_ctx_set_rom_root(ctx, root.toUtf8().constData());
        rh_ctx_set_store_path(ctx, db.toUtf8().constData());
        window.openLibrary(store, db, root, rules);

        if (store_is_read_only(store)) {
            QMessageBox::warning(
                &window, QCoreApplication::translate("rom-hamster", "Read-Only Library"),
                QCoreApplication::translate(
                    "rom-hamster",
                    "This library was created by a newer version of rom-hamster and is open in read-only mode.\n"
                    "Upgrade rom-hamster before writing to it."));
        }
        return true;
    };

    bool libraryOpened = false;
    if (!db.isEmpty()) {
        /* 命令行显式指定的库打不开是致命错误，不进入空窗口。 */
        const QString initialRoot = root.isEmpty() ? QFileInfo(db).absolutePath() : root;
        if (!openLibrary(initialRoot, db, false, false, false))
            return 1;
        libraryOpened = true;
    } else {
        if (root.isEmpty())
            root = settings.value(QStringLiteral("library/root")).toString();
        if (!root.isEmpty() && QFileInfo(root).isDir()) {
            bool declined = false;
            if (!openLibrary(root, QString(), false, true, true, &declined)) {
                /* 用户拒绝新建：此时没有原库可回退，停在空主窗口，
                 * 由后面的首启向导引导重新选目录；只有真实打开错误才退出。 */
                if (!declined)
                    return 1;
            } else {
                libraryOpened = true;
            }
        }
    }

    /* 选库目录选择器的起始目录：取当前库根（或上次库根）的上级目录。不会在
     * 一个库目录里面再建库，所以从父目录开始选更合理；顶级根（盘符根/“/”）
     * 的上级与自身相同，就回退到自身；没有任何已知库时回退到文档目录。
     * confirmNew 决定目标目录没有 romhamster.db 时是否先确认再新建空库。 */
    const auto parentDirOf = [](const QString &dir) -> QString {
        if (dir.isEmpty() || !QFileInfo(dir).isDir())
            return QString();
        const QString parent = QFileInfo(dir).absolutePath();
        return (parent.isEmpty() || parent == dir) ? dir : parent;
    };
    const auto pickerStartDir = [&]() -> QString {
        QString start = parentDirOf(root);
        if (start.isEmpty())
            start = parentDirOf(
                settings.value(QStringLiteral("library/root")).toString());
        if (start.isEmpty())
            start = QStandardPaths::writableLocation(
                QStandardPaths::DocumentsLocation);
        return start;
    };
    const auto chooseLibrary = [&](bool confirmNew) {
        const QString picked = QFileDialog::getExistingDirectory(
            &window,
            QCoreApplication::translate("rom-hamster", "Select ROM Library Root Directory"),
            pickerStartDir());
        if (!picked.isEmpty()) {
            /* 确认框选“否”时 openLibrary 会在动旧 store 之前返回 false，
             * 这里无需额外处理——当前打开的库自然保持不变。 */
            openLibrary(picked, QString(), true, confirmNew, false);
        }
    };
    /* 程序设置里的「切换库目录」：只有当前确实开着库才需要“确认新建”
     * （那才是切换）；没有库打开时（首启取消、或启动时拒绝新建）它就是
     * 建库入口，与首启向导同义，不再弹一次「新建 ROM 库？」。 */
    QObject::connect(&window, &MainWindow::openLibraryRequested, &window,
                     [&]() { chooseLibrary(store != nullptr); });

    /* 无库首启：先弹说明框，确认才进入目录选择；取消则停在空主窗口。
     * （菜单项「切换库目录」走 chooseLibrary，直接选目录，不重复说明。） */
    const auto promptFirstRun = [&]() {
        QMessageBox box(&window);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(QCoreApplication::translate("rom-hamster", "Welcome to rom-hamster"));
        box.setText(QCoreApplication::translate(
            "rom-hamster",
            "No ROM library is open yet.\n\n"
            "Choose a library directory to get started — rom-hamster will create its database "
            "(romhamster.db) there and import your ROMs into it. You can create or switch "
            "libraries anytime from 「设置 ▸ 程序设置 ▸ 切换库目录」."));
        box.setInformativeText(QCoreApplication::translate(
            "rom-hamster",
            "If you skip this step, the main window stays empty and ROMs cannot be imported."));
        QAbstractButton *chooseButton = box.addButton(
            QCoreApplication::translate("rom-hamster", "Choose Library"),
            QMessageBox::AcceptRole);
        box.addButton(QCoreApplication::translate("rom-hamster", "Skip"),
                      QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == chooseButton)
            /* 首启向导已说明会新建 romhamster.db，这里不再二次确认。 */
            chooseLibrary(false);
    };

    const QString screenshotPath = parser.value(screenshotOption);
    /* 无库启动：主窗口先出现，再由定时器弹说明框，避免一打开程序就弹框。
     * 取消后保留空主窗口，可从“设置 ▸ 程序设置 ▸ 切换库目录”重新选择。 */
    if (!libraryOpened && screenshotPath.isEmpty())
        QTimer::singleShot(0, &window, promptFirstRun);

    if (!screenshotPath.isEmpty()) {
        /* 等首帧布局完成再抓图，否则表格列宽可能还是初始值。 */
        QTimer::singleShot(500, &app, [&window, screenshotPath]() {
            const bool saved = window.grab().save(screenshotPath);
            if (!saved)
                qWarning("cannot write screenshot to %s",
                         screenshotPath.toUtf8().constData());
            QCoreApplication::exit(saved ? 0 : 1);
        });
    }
    if (!importDirs.isEmpty())
        window.openImportDirectories(importDirs);

    QObject::connect(&server, &QLocalServer::newConnection, &app, [&server, &window]() {
        QLocalSocket *connection = server.nextPendingConnection();
        if (connection == nullptr)
            return;
        QObject::connect(connection, &QLocalSocket::disconnected,
                         connection, &QLocalSocket::deleteLater);
        QObject::connect(connection, &QLocalSocket::readyRead, connection,
                         [connection, &window]() {
                             const QStringList arguments =
                                 QString::fromUtf8(connection->readAll())
                                     .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                             window.activateFromSecondInstance(arguments);
                         });
    });
    if (!server.listen(serverName))
        qWarning("Failed to start single-instance server: %s",
                 server.errorString().toUtf8().constData());

    UpdateChecker checker;
    QObject::connect(&checker, &UpdateChecker::updateAvailable, &window,
                     [&window](const QString &version, const QString &url) {
                         QMessageBox *box = new QMessageBox(&window);
                         box->setAttribute(Qt::WA_DeleteOnClose);
                         box->setWindowModality(Qt::NonModal);
                         box->setIcon(QMessageBox::Information);
                         box->setWindowTitle(
                             QCoreApplication::translate("rom-hamster", "New Version Available"));
                         box->setText(QCoreApplication::translate(
                                          "rom-hamster",
                                          "Version %1 is available. Open the download page?")
                                          .arg(version));
                         box->setStandardButtons(QMessageBox::Open | QMessageBox::Close);
                         QObject::connect(box, &QMessageBox::finished, box,
                                          [url](int result) {
                                              if (result == QMessageBox::Open)
                                                  QDesktopServices::openUrl(QUrl(url));
                                          });
                         box->show();
                     });
    checker.check(QString::fromLatin1(RH_UPDATE_CHECK_URL), 24);

    const int code = app.exec();

    server.close();
    rh_ctx_free(ctx);
    if (rules != nullptr)
        rh_platform_rules_free(rules);
    if (store != nullptr)
        store_close(store);
    return code;
}
