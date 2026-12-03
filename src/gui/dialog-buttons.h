#pragma once

#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QEvent>
#include <QMessageBox>
#include <QPushButton>

/*
 * Qt 的标准按钮文案（OK/Cancel/Close/Save/Yes/No…）来自 qtbase 自带的翻译文件。
 * 只装 Qt 运行库、没装 qtbase translations 时这些按钮会一直显示英文，
 * 与界面其它中文内容不一致。这里统一给出应用自己的译名。
 */
namespace rh_ui {

struct StandardButtonText {
    int id;
    const char *text;
};

inline const StandardButtonText *standardButtonTexts(int *count)
{
    static const StandardButtonText texts[] = {
        {QDialogButtonBox::Ok, QT_TRANSLATE_NOOP("RhStandardButton", "OK")},
        {QDialogButtonBox::Cancel, QT_TRANSLATE_NOOP("RhStandardButton", "Cancel")},
        {QDialogButtonBox::Close, QT_TRANSLATE_NOOP("RhStandardButton", "Close")},
        {QDialogButtonBox::Save, QT_TRANSLATE_NOOP("RhStandardButton", "Save")},
        {QDialogButtonBox::Open, QT_TRANSLATE_NOOP("RhStandardButton", "Open")},
        {QDialogButtonBox::Yes, QT_TRANSLATE_NOOP("RhStandardButton", "Yes")},
        {QDialogButtonBox::No, QT_TRANSLATE_NOOP("RhStandardButton", "No")},
    };
    *count = static_cast<int>(sizeof(texts) / sizeof(texts[0]));
    return texts;
}

inline QString standardButtonLabel(int id)
{
    int count = 0;
    const StandardButtonText *texts = standardButtonTexts(&count);
    for (int i = 0; i < count; i++) {
        if (texts[i].id == id)
            return QCoreApplication::translate("RhStandardButton", texts[i].text);
    }
    return QString();
}

inline void localizeStandardButtons(QDialogButtonBox *box)
{
    if (box == nullptr)
        return;
    int count = 0;
    const StandardButtonText *texts = standardButtonTexts(&count);
    for (int i = 0; i < count; i++) {
        QAbstractButton *button = box->button(
            static_cast<QDialogButtonBox::StandardButton>(texts[i].id));
        if (button != nullptr)
            button->setText(standardButtonLabel(texts[i].id));
    }
}

inline void localizeStandardButtons(QMessageBox *box)
{
    if (box == nullptr)
        return;
    int count = 0;
    const StandardButtonText *texts = standardButtonTexts(&count);
    for (int i = 0; i < count; i++) {
        QAbstractButton *button = box->button(
            static_cast<QMessageBox::StandardButton>(texts[i].id));
        if (button != nullptr)
            button->setText(standardButtonLabel(texts[i].id));
    }
}

/*
 * QMessageBox::question/information/warning 等静态便捷函数在各处直接用，
 * 逐个改写成实例代价太大；这里在消息框显示时统一本地化其中的标准按钮。
 */
class MessageBoxButtonLocalizer : public QObject
{
public:
    explicit MessageBoxButtonLocalizer(QObject *parent = nullptr)
        : QObject(parent) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Show
            || event->type() == QEvent::LayoutRequest) {
            if (auto *box = qobject_cast<QMessageBox *>(watched))
                localizeStandardButtons(box);
        }
        return QObject::eventFilter(watched, event);
    }
};

inline void installMessageBoxButtonLocalizer(QApplication *app)
{
    if (app != nullptr)
        app->installEventFilter(new MessageBoxButtonLocalizer(app));
}

} // namespace rh_ui
