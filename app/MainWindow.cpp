#include "MainWindow.h"

#include <QByteArray>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QShowEvent>
#include <QStatusBar>
#include <QToolBar>
#include <QWidget>

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("scChatPdfViewer"));
    resize(1024, 768);

    m_handle = PdfModule_Create();
    if (!m_handle) {
        QMessageBox::critical(this, QStringLiteral("错误"),
                              QStringLiteral("PdfModule_Create 失败"));
    }

    m_host = new QWidget(this);
    m_host->setMinimumSize(200, 200);
    m_host->setStyleSheet(QStringLiteral("background:white;"));
    setCentralWidget(m_host);

    QToolBar *bar = addToolBar(QStringLiteral("工具栏"));
    bar->addAction(QStringLiteral("打开"), this, &MainWindow::openPdf);
    bar->addSeparator();
    bar->addAction(QStringLiteral("上一页"), this, &MainWindow::prevPage);
    bar->addAction(QStringLiteral("下一页"), this, &MainWindow::nextPage);
    bar->addSeparator();
    bar->addAction(QStringLiteral("放大"), this, &MainWindow::zoomIn);
    bar->addAction(QStringLiteral("缩小"), this, &MainWindow::zoomOut);
    bar->addSeparator();

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setPlaceholderText(QStringLiteral("搜索文本"));
    m_searchEdit->setMaximumWidth(180);
    bar->addWidget(m_searchEdit);
    bar->addAction(QStringLiteral("搜索"), this, &MainWindow::searchText);

    m_pageInfo = new QLabel(QStringLiteral("0 / 0"), this);
    statusBar()->addWidget(m_pageInfo);
}

MainWindow::~MainWindow()
{
    if (m_handle) {
        PdfModule_Preview_Detach(m_handle);
        PdfModule_Destroy(m_handle);
        m_handle = nullptr;
    }
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    if (!m_attached) attachPreview();
}

void MainWindow::attachPreview()
{
    if (!m_handle || !m_host) return;
    m_attached = true;
    const int rc = PdfModule_Preview_Attach(
        m_handle, static_cast<PdfWinformId>(m_host->winId()));
    if (rc != 0) {
        QMessageBox::warning(this, QStringLiteral("预览"),
                             QStringLiteral("PdfModule_Preview_Attach 失败"));
    }
}

void MainWindow::openPdf()
{
    if (!m_handle) return;

    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开 PDF"), QString(),
        QStringLiteral("PDF 文件 (*.pdf)"));
    if (path.isEmpty()) return;

    const QByteArray utf8 = path.toUtf8();
    char err[PDF_ERROR_BUF_LEN] = {0};
    const int rc = PdfModule_Preview_Load(
        m_handle, utf8.constData(), err, PDF_ERROR_BUF_LEN);
    if (rc != 0) {
        QMessageBox::warning(
            this, QStringLiteral("打开失败"),
            err[0] ? QString::fromUtf8(err) : QStringLiteral("加载 PDF 失败"));
        return;
    }
    updatePageInfo();
}

void MainWindow::prevPage()
{
    if (!m_handle) return;
    PdfModule_Preview_PrevPage(m_handle);
    updatePageInfo();
}

void MainWindow::nextPage()
{
    if (!m_handle) return;
    PdfModule_Preview_NextPage(m_handle);
    updatePageInfo();
}

void MainWindow::zoomIn()
{
    if (m_handle) PdfModule_Preview_ZoomIn(m_handle);
}

void MainWindow::zoomOut()
{
    if (m_handle) PdfModule_Preview_ZoomOut(m_handle);
}

void MainWindow::searchText()
{
    if (!m_handle) return;
    const QString text = m_searchEdit->text();
    const QByteArray utf8 = text.toUtf8();
    const bool found = PdfModule_Preview_SearchText(m_handle, utf8.constData());
    statusBar()->showMessage(
        found ? QStringLiteral("找到：%1").arg(text)
              : QStringLiteral("未找到：%1").arg(text),
        3000);
}

void MainWindow::updatePageInfo()
{
    if (!m_handle) return;
    const int cur = PdfModule_Preview_GetCurrentPage(m_handle);
    const int total = PdfModule_Preview_GetPageCount(m_handle);
    m_pageInfo->setText(total > 0
                            ? QStringLiteral("%1 / %2").arg(cur + 1).arg(total)
                            : QStringLiteral("0 / 0"));
}
