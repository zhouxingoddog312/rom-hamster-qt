#include "import-confirm-dialog.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

ImportConfirmDialog::ImportConfirmDialog(const QString &title,
                                         const QString &text,
                                         const QString &details,
                                         bool withDatOption, QWidget *parent)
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

    auto *buttonRow = new QHBoxLayout;
    buttonRow->addStretch(1);
    auto *cancel = new QPushButton(tr("Cancel"), this);
    cancel->setAutoDefault(false);
    auto *accept = new QPushButton(withDatOption ? tr("Continue") : tr("Close"),
                                   this);
    accept->setDefault(true);
    buttonRow->addWidget(cancel);
    buttonRow->addWidget(accept);
    layout->addLayout(buttonRow);

    m_detailButton = new QPushButton(tr("Show Details"), this);
    m_detailButton->setAutoDefault(false);
    m_detailButton->setCheckable(true);
    auto *detailRow = new QHBoxLayout;
    detailRow->addWidget(m_detailButton);
    detailRow->addStretch(1);
    layout->addLayout(detailRow);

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

    resize(560, 0);
}

bool ImportConfirmDialog::datNamesChecked() const
{
    return m_datNames != nullptr && m_datNames->isChecked();
}

void ImportConfirmDialog::toggleDetails()
{
    const bool shown = m_detailButton->isChecked();
    m_detailButton->setText(shown ? tr("Hide Details") : tr("Show Details"));
    m_detailBox->setVisible(shown);
    if (shown)
        resize(width() < 720 ? 720 : width(), 560);
    else
        adjustSize();
}
