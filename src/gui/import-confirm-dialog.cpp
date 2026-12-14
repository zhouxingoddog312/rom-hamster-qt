#include "import-confirm-dialog.h"

#include <QCheckBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextDocument>
#include <QTimer>
#include <QRadioButton>
#include <QVBoxLayout>

ImportConfirmDialog::ImportConfirmDialog(const QString &title,
                                         const QString &text,
                                         const QString &details,
                                         bool withDatOption,
                                         const QStringList &collisions,
                                         QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(title);
    setModal(true);

    auto *layout = new QVBoxLayout(this);

    auto *message = new QLabel(text, this);
    message->setWordWrap(true);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(message);

    if (withDatOption) {
        m_datNames = new QCheckBox(
            tr("Use DAT standard file names when matched (recommended)"), this);
        m_datNames->setChecked(true);
        layout->addWidget(m_datNames);
    }

    if (!collisions.isEmpty())
        addCollisionGroup(collisions);

    /* 按钮行固定在详情区之上：展开详情时向下生长，按钮位置不变。 */
    auto *buttonRow = new QHBoxLayout;
    /* 没有导入选项时这个框只是通知（不会执行任何操作），按钮用「确定」：
     * 「确认」意味着批准一个动作，这里并没有可批准的东西。 */
    auto *accept = new QPushButton(withDatOption ? tr("Continue") : tr("OK"),
                                   this);
    accept->setDefault(true);
    auto *cancel = new QPushButton(tr("Cancel"), this);
    cancel->setAutoDefault(false);
    m_detailButton = new QPushButton(tr("Show Details"), this);
    m_detailButton->setAutoDefault(false);
    m_detailButton->setCheckable(true);
    buttonRow->addWidget(accept);
    buttonRow->addWidget(cancel);
    buttonRow->addStretch(1);
    buttonRow->addWidget(m_detailButton);
    layout->addLayout(buttonRow);

    /* 详情区在按钮行下方，只向下扩展。高度由内容决定（见 toggleDetails）。 */
    m_detailBox = new QWidget(this);
    auto *detailLayout = new QVBoxLayout(m_detailBox);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    m_detailView = new QPlainTextEdit(m_detailBox);
    m_detailView->setReadOnly(true);
    m_detailView->setPlainText(details);
    detailLayout->addWidget(m_detailView);
    m_detailBox->setVisible(false);
    layout->addWidget(m_detailBox);

    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(accept, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_detailButton, &QPushButton::toggled, this,
            &ImportConfirmDialog::toggleDetails);

    /* 纯信息框（没有 DAT 选项、也没有冲突要选）只有“关闭”一个动作，
     * 再摆一个“取消”就是两个按钮做同一件事。 */
    if (!withDatOption && collisions.isEmpty())
        cancel->hide();

    /* 宽度在构造时就锁死：按摘要单行的理想宽度夹在 [620, 900]。
     * 折叠 / 展开宽度完全一致 → 按钮上方文字不重排，详情框也始终和
     * 对话框同宽，不会被 adjustSize 挤窄。 */
    const int margins = layout->contentsMargins().left()
                      + layout->contentsMargins().right();
    const int idealWidth = message->sizeHint().width() + margins + 4;
    const int fixedWidth = qBound(620, idealWidth, 900);
    m_fixedWidth = fixedWidth;
    setFixedWidth(fixedWidth);

    /* 详情视图按 WidgetWidth 换行：文档宽度跟随视口宽度，等布局完成后
     * 再测高（见 fitDetailHeight），避免隐藏状态下测到错误高度。 */
    m_detailView->setLineWrapMode(QPlainTextEdit::WidgetWidth);

    /* 记录折叠时的自然高度（详情隐藏），收起时精确还原。 */
    adjustSize();
    m_collapsedSize = size();
}

void ImportConfirmDialog::addCollisionGroup(const QStringList &collisions)
{
    auto *group = new QGroupBox(
        tr("These files already exist in the target directories:"), this);
    auto *groupLayout = new QVBoxLayout(group);

    m_collisionOverwrite = new QRadioButton(
        tr("Overwrite (old files move to the recycle bin)"), group);
    m_collisionCoexist = new QRadioButton(
        tr("Keep both (new files get a \"(2)\" suffix)"), group);
    m_collisionSkip = new QRadioButton(tr("Skip these files"), group);
    m_collisionSkip->setChecked(true);

    groupLayout->addWidget(m_collisionOverwrite);
    groupLayout->addWidget(m_collisionCoexist);
    groupLayout->addWidget(m_collisionSkip);
    layout()->addWidget(group);

    auto *list = new QLabel(collisions.join(QLatin1Char('\n')), group);
    list->setWordWrap(false);
    list->setTextInteractionFlags(Qt::TextSelectableByMouse);
    list->setStyleSheet(QStringLiteral("font-family: monospace;"));
    groupLayout->addWidget(list);
}

bool ImportConfirmDialog::datNamesChecked() const
{
    return m_datNames != nullptr && m_datNames->isChecked();
}

int ImportConfirmDialog::collisionAction() const
{
    if (m_collisionOverwrite == nullptr)
        return -1;
    if (m_collisionOverwrite->isChecked())
        return 1; /* RH_COLLISION_OVERWRITE */
    if (m_collisionCoexist->isChecked())
        return 2; /* RH_COLLISION_COEXIST */
    return 0;     /* RH_COLLISION_SKIP */
}

void ImportConfirmDialog::fitDetailHeight()
{
    if (!m_expanded)
        return;
    /* 用独立 QTextDocument 测量文本真实渲染高度。
     * 关键：不读 m_detailView 自带的 document。QPlainTextEdit 在
     * WidgetWidth 模式下，文档宽度要等视口真正完成布局/绘制后才更新，
     * 在构造里或 0ms 定时器那一刻宽度还没就位，size().height() 只会
     * 测出约一行——这是前几次失败的根因。这里文本宽度由对话框固定宽度
     * 反推，完全确定，与 widget 的布局/绘制时机无关。 */
    QTextDocument doc;
    doc.setPlainText(m_detailView->toPlainText());
    doc.setDefaultFont(m_detailView->font());
    const auto lm = layout()->contentsMargins();
    const int avail = m_fixedWidth - lm.left() - lm.right();
    const int frame = m_detailView->frameWidth();
    const int textWidth = qMax(100, avail - 2 * frame - 4);
    doc.setTextWidth(textWidth);
    doc.adjustSize();
    const int content = static_cast<int>(doc.size().height());
    const int chrome = 2 * frame + 8;
    const int minimum = m_detailView->fontMetrics().lineSpacing() + chrome;
    const int h = qBound(minimum, content + chrome, 360);
    m_detailView->setFixedHeight(h);
    setFixedSize(m_fixedWidth, m_collapsedSize.height() + h + layout()->spacing());
}

void ImportConfirmDialog::toggleDetails()
{
    const bool shown = m_detailButton->isChecked();
    m_detailButton->setText(shown ? tr("Hide Details") : tr("Show Details"));

    if (shown) {
        m_expanded = true;
        m_detailBox->setVisible(true);
        /* 先占一行高度避免空白，随后同步测量并贴合。测量用独立文档，
         * 不依赖 widget 布局事件时机，所以无需 0ms 定时器。 */
        const int prov = m_detailView->fontMetrics().lineSpacing()
                       + 2 * m_detailView->frameWidth() + 8;
        m_detailView->setFixedHeight(prov);
        setFixedSize(m_fixedWidth,
                     m_collapsedSize.height() + prov + layout()->spacing());
        fitDetailHeight();
    } else {
        m_detailBox->setVisible(false);
        m_expanded = false;
        /* 精确还原折叠尺寸，宽度不变。 */
        setFixedSize(m_fixedWidth, m_collapsedSize.height());
    }
}
