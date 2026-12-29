/*
 * config-paths.h —— 设置里可编辑的配置文件路径
 *
 * 用户覆盖统一放在 g_get_user_config_dir()/rom-hamster 下：
 *   platforms.conf
 *   dats/sources.conf
 *   frontends/<name>.conf
 * 只读的出厂模板来自 rh_path_data_dir_candidates()。
 */
#ifndef RH_GUI_CONFIG_PATHS_H
#define RH_GUI_CONFIG_PATHS_H

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include "core-bridge.h"

inline QString guiConfigDir()
{
    return QDir(QString::fromUtf8(g_get_user_config_dir()))
        .filePath(QStringLiteral("rom-hamster"));
}

inline QString guiPlatformsOverridePath()
{
    return QDir(guiConfigDir()).filePath(QStringLiteral("platforms.conf"));
}

inline QString guiDatSourcesOverridePath()
{
    return QDir(guiConfigDir()).filePath(QStringLiteral("dats/sources.conf"));
}

inline QString guiFrontendsOverrideDir()
{
    return QDir(guiConfigDir()).filePath(QStringLiteral("frontends"));
}

inline QString guiDataFile(const QString &relative)
{
    GPtrArray *dirs = rh_path_data_dir_candidates();
    QString found;
    for (guint i = 0; i < dirs->len; i++) {
        const char *dir = static_cast<const char *>(g_ptr_array_index(dirs, i));
        const QString candidate = QDir(QString::fromUtf8(dir)).filePath(relative);
        if (QFileInfo::exists(candidate)) {
            found = candidate;
            break;
        }
    }
    g_ptr_array_free(dirs, TRUE);
    return found;
}

inline QString guiDataDir()
{
    GPtrArray *dirs = rh_path_data_dir_candidates();
    const QString first = dirs->len > 0
        ? QString::fromUtf8(static_cast<const char *>(g_ptr_array_index(dirs, 0)))
        : QString();
    g_ptr_array_free(dirs, TRUE);
    return first;
}

/* 实际生效的平台规则：用户覆盖优先，其次出厂模板。 */
inline QString guiActivePlatformsPath()
{
    const QString user = guiPlatformsOverridePath();
    if (QFileInfo::exists(user))
        return user;
    return guiDataFile(QStringLiteral("platforms.conf"));
}

/* 前端规格候选：用户覆盖目录 + 出厂/开发数据目录。
 * 按文件名去重——同一个前端可能在安装目录和用户目录各有一份，只列一次，
 * 且**用户覆盖优先**：编辑器存的是用户目录那份，导出也必须用它，
 * 否则改了半天名字/清单路径都不生效（出厂模板只作兜底）。 */
inline QStringList guiFrontendSpecFiles()
{
    QStringList dirs;
    GPtrArray *candidates = rh_path_data_dir_candidates();
    for (guint i = 0; i < candidates->len; i++) {
        const char *dir = static_cast<const char *>(g_ptr_array_index(candidates, i));
        dirs.append(QDir(QString::fromUtf8(dir)).filePath(QStringLiteral("frontends")));
    }
    g_ptr_array_free(candidates, TRUE);

    QStringList files;
    QStringList names;
    auto collect = [&files, &names](const QString &dir) {
        const QFileInfoList entries =
            QDir(dir).entryInfoList({QStringLiteral("*.conf")}, QDir::Files, QDir::Name);
        for (const QFileInfo &entry : entries) {
            const QString name = entry.completeBaseName();
            if (names.contains(name))
                continue;
            names.append(name);
            files.append(entry.absoluteFilePath());
        }
    };

    /* 用户目录先收：出厂也有同名规格时，用户的覆盖生效。 */
    collect(guiFrontendsOverrideDir());
    for (const QString &dir : dirs)
        collect(dir);
    return files;
}

#endif /* RH_GUI_CONFIG_PATHS_H */
