#include "MainWindow.h"

#include <QByteArray>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QShowEvent>
#include <QStatusBar>
#include <QToolBar>
#include <QWidget>

#include "scChatPdfEditApi.h"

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

    // v3 编辑演示菜单（docs/EDIT_V3_SCHEDULE.md M1 验证入口）
    QMenu *editMenu = menuBar()->addMenu(QStringLiteral("编辑"));
    editMenu->addAction(QStringLiteral("顺时针旋转当前页 90° 并另存为…"),
                        this, &MainWindow::rotateCurrentPageSaveAs);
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
    m_pdfPath = path;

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

void MainWindow::rotateCurrentPageSaveAs()
{
    if (!m_handle || m_pdfPath.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("编辑"),
                                 QStringLiteral("请先打开一个 PDF 文件"));
        return;
    }

    const QString out = QFileDialog::getSaveFileName(
        this, QStringLiteral("旋转后另存为"), QString(),
        QStringLiteral("PDF 文件 (*.pdf)"));
    if (out.isEmpty()) return;

    char err[PDF_ERROR_BUF_LEN] = {0};
    PdfEditHandle ed = nullptr;
    if (PdfEdit_Open(m_pdfPath.toUtf8().constData(), nullptr,
                     &ed, err, PDF_ERROR_BUF_LEN) != PDF_EDIT_OK) {
        QMessageBox::warning(this, QStringLiteral("编辑"),
                             QStringLiteral("打开编辑会话失败: %1").arg(err));
        return;
    }

    const int page = PdfModule_Preview_GetCurrentPage(m_handle);
    int rotation = 0;
    PdfEditPageInfo info;
    info.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
    info.h.version = PDF_EDIT_API_VERSION;
    if (PdfEdit_GetPageInfo(ed, page, &info) == PDF_EDIT_OK) {
        rotation = info.rotation;
    }

    const int rc1 = PdfEdit_SetPageRotation(ed, page, (rotation + 90) % 360);
    if (rc1 != PDF_EDIT_OK) {
        QMessageBox::warning(this, QStringLiteral("编辑"),
                             QStringLiteral("旋转失败（rc=%1）").arg(rc1));
        PdfEdit_Close(ed);
        return;
    }

    PdfEditSaveOptions so = {};
    so.h.structSize = static_cast<int>(sizeof(PdfEditSaveOptions));
    so.h.version = PDF_EDIT_API_VERSION;
    so.makeBackup = 1;   // 其余走默认（Full、garbage=2、保留原加密）
    const int rc2 = PdfEdit_Save(ed, out.toUtf8().constData(),
                                 &so, err, PDF_ERROR_BUF_LEN);
    PdfEdit_Close(ed);
    if (rc2 != PDF_EDIT_OK) {
        QMessageBox::warning(this, QStringLiteral("编辑"),
                             QStringLiteral("保存失败: %1").arg(err));
        return;
    }

    // 预览切到新文件，肉眼确认旋转生效
    if (PdfModule_Preview_Load(m_handle, out.toUtf8().constData(),
                               err, PDF_ERROR_BUF_LEN) == 0) {
        m_pdfPath = out;
    }
    updatePageInfo();
}
