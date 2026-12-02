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

    /* 打开库并把结果交给主窗口；dbPath 为空表示用 <root>/romhamster.db。
     * persist 为真时把根目录记为“上次使用”（手动选择路径）。 */
    const auto openLibrary = [&](const QString &libraryRoot,
                                 const QString &dbPath, bool persist) -> bool {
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
        if (!openLibrary(initialRoot, db, false))
            return 1;
        libraryOpened = true;
    } else {
        if (root.isEmpty())
            root = settings.value(QStringLiteral("library/root")).toString();
        if (!root.isEmpty() && QFileInfo(root).isDir()) {
            if (!openLibrary(root, QString(), false))
                return 1;
            libraryOpened = true;
        }
    }

    window.show();

    const auto chooseLibrary = [&]() {
        const QString picked = QFileDialog::getExistingDirectory(
            &window,
            QCoreApplication::translate("rom-hamster", "Select ROM Library Root Directory"),
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
        if (!picked.isEmpty())
            openLibrary(picked, QString(), true);
    };
    QObject::connect(&window, &MainWindow::openLibraryRequested, &window, chooseLibrary);

    const QString screenshotPath = parser.value(screenshotOption);
    /* 无库启动：主窗口先出现，再由定时器弹出目录选择，避免一打开程序就弹框。
     * 取消后保留空主窗口，可从“管理游戏 ▸ 打开库…”重新选择。 */
    if (!libraryOpened && screenshotPath.isEmpty())
        QTimer::singleShot(0, &window, chooseLibrary);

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
