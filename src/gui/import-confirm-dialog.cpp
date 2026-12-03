#include "import-confirm-dialog.h"

#include <QCheckBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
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
    auto *accept = new QPushButton(withDatOption ? tr("Continue") : tr("Close"),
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

    /* 详情区在按钮行下方，只向下扩展。 */
    m_detailBox = new QWidget(this);
    auto *detailLayout = new QVBoxLayout(m_detailBox);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    auto *view = new QPlainTextEdit(m_detailBox);
    view->setReadOnly(true);
    view->setPlainText(details);
    view->setMinimumHeight(240);
    detailLayout->addWidget(view);
    m_detailBox->setVisible(false);
    layout->addWidget(m_detailBox, 1);

    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(accept, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_detailButton, &QPushButton::toggled, this,
            &ImportConfirmDialog::toggleDetails);

    setMinimumWidth(620);
    resize(620, 0);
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

void ImportConfirmDialog::toggleDetails()
{
    const bool shown = m_detailButton->isChecked();
    m_detailButton->setText(shown ? tr("Hide Details") : tr("Show Details"));

    if (shown) {
        if (!m_expanded)
            m_collapsedSize = size();
        m_expanded = true;
        m_detailBox->setVisible(true);
        resize(width() < 760 ? 760 : width(), 560);
    } else {
        m_detailBox->setVisible(false);
        /* 先让布局按隐藏后的尺寸重新计算，再精确还原到展开前记录的尺寸，
         * 避免收起后仍残留展开时的高度。 */
        adjustSize();
        if (m_collapsedSize.isValid())
            resize(m_collapsedSize);
    }
}
