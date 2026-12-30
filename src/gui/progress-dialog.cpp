#include "progress-dialog.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

RhProgressDialog::RhProgressDialog(const QString &text, int maximum,
                                   QWidget *parent)
    : QDialog(parent)
{
    setWindowModality(Qt::WindowModal);

    m_label = new QLabel(text, this);
    m_label->setWordWrap(true);

    m_bar = new QProgressBar(this);
    m_bar->setRange(0, maximum > 0 ? maximum : 1);
    m_bar->setValue(0);

    m_cancel = new QPushButton(tr("Cancel"), this);
    connect(m_cancel, &QPushButton::clicked, this, &RhProgressDialog::canceled);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(m_cancel);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_label);
    layout->addWidget(m_bar);
    layout->addLayout(buttons);
}

void RhProgressDialog::setMaximum(int maximum)
{
    m_bar->setMaximum(maximum > 0 ? maximum : 1);
}

void RhProgressDialog::setValue(int value)
{
    /* 关键：只改控件，不调用 processEvents()。 */
    m_bar->setValue(value);
}

void RhProgressDialog::setLabelText(const QString &text)
{
    m_label->setText(text);
}

void RhProgressDialog::setCancelButton(QPushButton *button)
{
    if (m_cancel != nullptr) {
        m_cancel->hide();
        m_cancel->setEnabled(false);
    }
    m_cancel = button;
}
