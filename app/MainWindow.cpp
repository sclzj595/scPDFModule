#include "MainWindow.h"

#include <QByteArray>
#include <QDir>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QShowEvent>
#include <QStatusBar>
#include <QTemporaryFile>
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

    // v3 页面管理演示菜单（M2 验证入口）：作用于内存工作副本，操作后刷新预览
    QMenu *pageMenu = menuBar()->addMenu(QStringLiteral("页面"));
    pageMenu->addAction(QStringLiteral("删除当前页"), this, &MainWindow::editDeleteCurrentPage);
    pageMenu->addAction(QStringLiteral("上移当前页"), this, &MainWindow::editMoveCurrentPageUp);
    pageMenu->addAction(QStringLiteral("下移当前页"), this, &MainWindow::editMoveCurrentPageDown);
    pageMenu->addSeparator();
    pageMenu->addAction(QStringLiteral("在当前页后插入空白页"), this, &MainWindow::editInsertBlankPage);
    pageMenu->addAction(QStringLiteral("在当前页后插入 PDF…"), this, &MainWindow::editInsertPdf);
    pageMenu->addAction(QStringLiteral("顺时针旋转当前页 90°"), this, &MainWindow::editRotateCurrentPage);
    pageMenu->addAction(QStringLiteral("提取当前页另存为…"), this, &MainWindow::editExtractCurrentPage);
    pageMenu->addSeparator();
    pageMenu->addAction(QStringLiteral("撤销"), this, &MainWindow::editUndo);
    pageMenu->addAction(QStringLiteral("重做"), this, &MainWindow::editRedo);
    pageMenu->addAction(QStringLiteral("批量：全部页顺时针旋转 90°（一步撤销）"), this, &MainWindow::editRotateAllPages);
    pageMenu->addSeparator();
    pageMenu->addAction(QStringLiteral("保存另存为…"), this, &MainWindow::editSaveAs);
}

MainWindow::~MainWindow()
{
    closeEditSession();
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
    m_pdfPath = path;
    m_previewTemp.reset();
    reopenEditSession(path);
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
    QString text = total > 0
                       ? QStringLiteral("%1 / %2").arg(cur + 1).arg(total)
                       : QStringLiteral("0 / 0");
    if (m_edit && PdfEdit_IsModified(m_edit))
        text += QStringLiteral(" · 已修改（未保存）");
    m_pageInfo->setText(text);
}

int MainWindow::currentPage0() const
{
    if (!m_handle) return 0;
    return PdfModule_Preview_GetCurrentPage(m_handle);
}

void MainWindow::closeEditSession()
{
    if (m_edit) {
        PdfEdit_Close(m_edit);
        m_edit = nullptr;
    }
}

bool MainWindow::reopenEditSession(const QString &path)
{
    closeEditSession();
    if (path.isEmpty()) return false;

    char err[PDF_ERROR_BUF_LEN] = {0};
    PdfEditHandle ed = nullptr;
    if (PdfEdit_Open(path.toUtf8().constData(), nullptr,
                     &ed, err, PDF_ERROR_BUF_LEN) != PDF_EDIT_OK) {
        statusBar()->showMessage(
            QStringLiteral("编辑会话未打开（仅预览）：%1")
                .arg(err[0] ? QString::fromUtf8(err) : QStringLiteral("未知错误")),
            5000);
        return false;
    }
    m_edit = ed;
    return true;
}

bool MainWindow::ensureEditSession()
{
    if (m_edit) return true;
    if (m_pdfPath.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("编辑"),
                                 QStringLiteral("请先打开一个 PDF 文件"));
        return false;
    }
    return reopenEditSession(m_pdfPath);
}

bool MainWindow::checkEditResult(const QString &what, int rc, const char *err)
{
    if (rc == PDF_EDIT_OK) return true;
    char buf[PDF_ERROR_BUF_LEN] = {0};
    if (!err || !err[0]) {
        if (m_edit) PdfEdit_LastError(m_edit, buf, PDF_ERROR_BUF_LEN);
        err = buf;
    }
    const QString msg = (err && err[0]) ? QString::fromUtf8(err) : QStringLiteral("未知错误");
    QMessageBox::warning(this, QStringLiteral("编辑"),
                         QStringLiteral("%1失败: %2（rc=%3）").arg(what, msg).arg(rc));
    return false;
}

bool MainWindow::refreshPreviewFromEdit()
{
    if (!m_edit || !m_handle) return false;

    char err[PDF_ERROR_BUF_LEN] = {0};
    void *pdfData = nullptr;
    int len = 0;
    const int rc = PdfEdit_ExportBuffer(m_edit, nullptr, &pdfData, &len, err, PDF_ERROR_BUF_LEN);
    if (rc != PDF_EDIT_OK) {
        checkEditResult(QStringLiteral("刷新预览"), rc, err);
        return false;
    }

    // Preview_Load 只接受文件路径：把工作副本导成临时 PDF 再加载，临时文件保留到下次刷新
    auto tmp = std::unique_ptr<QTemporaryFile>(
        new QTemporaryFile(QDir::tempPath() + QStringLiteral("/scpdf_preview_XXXXXX.pdf")));
    const bool ok = tmp->open() &&
                    tmp->write(static_cast<const char *>(pdfData), len) == len;
    tmp->close();
    PdfEdit_FreeBuffer(pdfData);
    if (!ok) {
        QMessageBox::warning(this, QStringLiteral("预览"),
                             QStringLiteral("写预览临时文件失败"));
        return false;
    }

    const QByteArray utf8 = tmp->fileName().toUtf8();
    if (PdfModule_Preview_Load(m_handle, utf8.constData(), err, PDF_ERROR_BUF_LEN) != 0) {
        QMessageBox::warning(this, QStringLiteral("预览"),
                             QStringLiteral("预览刷新失败: %1").arg(QString::fromUtf8(err)));
        return false;
    }
    m_previewTemp = std::move(tmp);
    updatePageInfo();
    return true;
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
        m_previewTemp.reset();
        reopenEditSession(out);
    }
    updatePageInfo();
}

// ---------------------------------------------------------------------------
// 页面管理演示（M2）：保存另存为之前所有修改只留在 m_edit 的内存工作副本里
// ---------------------------------------------------------------------------

void MainWindow::editDeleteCurrentPage()
{
    if (!ensureEditSession()) return;
    const int count = PdfEdit_GetPageCount(m_edit);
    if (count <= 1) {
        QMessageBox::information(this, QStringLiteral("编辑"),
                                 QStringLiteral("只剩一页，不能删除"));
        return;
    }
    const int page = currentPage0();
    if (page < 0 || page >= count) return;
    if (!checkEditResult(QStringLiteral("删除当前页"),
                         PdfEdit_DeletePages(m_edit, &page, 1))) {
        return;
    }
    refreshPreviewFromEdit();
}

void MainWindow::editMoveCurrentPageUp()
{
    if (!ensureEditSession()) return;
    const int page = currentPage0();
    if (page <= 0) return;
    if (!checkEditResult(QStringLiteral("上移当前页"),
                         PdfEdit_MovePage(m_edit, page, page - 1))) {
        return;
    }
    refreshPreviewFromEdit();
}

void MainWindow::editMoveCurrentPageDown()
{
    if (!ensureEditSession()) return;
    const int page = currentPage0();
    const int count = PdfEdit_GetPageCount(m_edit);
    if (page < 0 || page >= count - 1) return;
    if (!checkEditResult(QStringLiteral("下移当前页"),
                         PdfEdit_MovePage(m_edit, page, page + 1))) {
        return;
    }
    refreshPreviewFromEdit();
}

void MainWindow::editInsertBlankPage()
{
    if (!ensureEditSession()) return;
    const int count = PdfEdit_GetPageCount(m_edit);
    const int page = currentPage0();
    const int at = qBound(0, page + 1, count);

    // 空白页默认沿用当前页 MediaBox 尺寸，取不到时回退 A4（595 x 842 pt）
    double w = 595.0, h = 842.0;
    PdfEditPageInfo pi;
    pi.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
    pi.h.version = PDF_EDIT_API_VERSION;
    if (page >= 0 && page < count && PdfEdit_GetPageInfo(m_edit, page, &pi) == PDF_EDIT_OK) {
        if (pi.mediaWPt > 0 && pi.mediaHPt > 0) {
            w = pi.mediaWPt;
            h = pi.mediaHPt;
        } else if (pi.widthPt > 0 && pi.heightPt > 0) {
            const bool swap = (pi.rotation == 90 || pi.rotation == 270);
            w = swap ? pi.heightPt : pi.widthPt;
            h = swap ? pi.widthPt : pi.heightPt;
        }
    }
    if (!checkEditResult(QStringLiteral("插入空白页"),
                         PdfEdit_InsertBlankPage(m_edit, at, w, h))) {
        return;
    }
    refreshPreviewFromEdit();
}

void MainWindow::editInsertPdf()
{
    if (!ensureEditSession()) return;
    const QString src = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择要插入的 PDF"), QString(),
        QStringLiteral("PDF 文件 (*.pdf)"));
    if (src.isEmpty()) return;

    const int count = PdfEdit_GetPageCount(m_edit);
    const int at = qBound(0, currentPage0() + 1, count);
    char err[PDF_ERROR_BUF_LEN] = {0};
    const int rc = PdfEdit_InsertPdf(m_edit, at, src.toUtf8().constData(), nullptr,
                                     nullptr, 0, err, PDF_ERROR_BUF_LEN);
    if (!checkEditResult(QStringLiteral("插入 PDF"), rc, err)) return;
    refreshPreviewFromEdit();
}

void MainWindow::editRotateCurrentPage()
{
    if (!ensureEditSession()) return;
    const int page = currentPage0();
    int rotation = 0;
    PdfEditPageInfo info;
    info.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
    info.h.version = PDF_EDIT_API_VERSION;
    if (PdfEdit_GetPageInfo(m_edit, page, &info) == PDF_EDIT_OK) rotation = info.rotation;
    if (!checkEditResult(QStringLiteral("旋转当前页"),
                         PdfEdit_SetPageRotation(m_edit, page, (rotation + 90) % 360))) {
        return;
    }
    refreshPreviewFromEdit();
}

void MainWindow::editExtractCurrentPage()
{
    if (!ensureEditSession()) return;
    const QString out = QFileDialog::getSaveFileName(
        this, QStringLiteral("提取当前页另存为"), QString(),
        QStringLiteral("PDF 文件 (*.pdf)"));
    if (out.isEmpty()) return;

    const int page = currentPage0();
    char err[PDF_ERROR_BUF_LEN] = {0};
    const int rc = PdfEdit_ExtractPages(m_edit, &page, 1, out.toUtf8().constData(),
                                        nullptr, err, PDF_ERROR_BUF_LEN);
    if (!checkEditResult(QStringLiteral("提取当前页"), rc, err)) return;
    statusBar()->showMessage(QStringLiteral("已提取当前页到：%1").arg(out), 4000);
}

void MainWindow::editUndo()
{
    if (!ensureEditSession()) return;
    if (!PdfEdit_CanUndo(m_edit)) {
        statusBar()->showMessage(QStringLiteral("没有可撤销的操作"), 2000);
        return;
    }
    if (checkEditResult(QStringLiteral("撤销"), PdfEdit_Undo(m_edit)))
        refreshPreviewFromEdit();
}

void MainWindow::editRedo()
{
    if (!ensureEditSession()) return;
    if (!PdfEdit_CanRedo(m_edit)) {
        statusBar()->showMessage(QStringLiteral("没有可重做的操作"), 2000);
        return;
    }
    if (checkEditResult(QStringLiteral("重做"), PdfEdit_Redo(m_edit)))
        refreshPreviewFromEdit();
}

void MainWindow::editRotateAllPages()
{
    if (!ensureEditSession()) return;
    const int count = PdfEdit_GetPageCount(m_edit);
    if (count <= 0) return;

    // BeginBatch -> 逐页 SetPageRotation -> EndBatch：整批合并为一步撤销
    if (!checkEditResult(QStringLiteral("开始批量事务"),
                         PdfEdit_BeginBatch(m_edit, "全部页顺时针旋转 90°"))) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        int rotation = 0;
        PdfEditPageInfo info;
        info.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
        info.h.version = PDF_EDIT_API_VERSION;
        if (PdfEdit_GetPageInfo(m_edit, i, &info) == PDF_EDIT_OK) rotation = info.rotation;
        const int rc = PdfEdit_SetPageRotation(m_edit, i, (rotation + 90) % 360);
        if (rc != PDF_EDIT_OK) {
            PdfEdit_CancelBatch(m_edit);
            checkEditResult(QStringLiteral("批量旋转第 %1 页").arg(i + 1), rc);
            return;
        }
    }
    const int rc = PdfEdit_EndBatch(m_edit);
    if (!checkEditResult(QStringLiteral("结束批量事务"), rc)) return;
    if (refreshPreviewFromEdit()) {
        statusBar()->showMessage(
            QStringLiteral("已旋转全部 %1 页（一次撤销可整体还原）").arg(count), 4000);
    }
}

void MainWindow::editSaveAs()
{
    if (!ensureEditSession()) return;
    const QString out = QFileDialog::getSaveFileName(
        this, QStringLiteral("保存编辑结果为"), QString(),
        QStringLiteral("PDF 文件 (*.pdf)"));
    if (out.isEmpty()) return;

    char err[PDF_ERROR_BUF_LEN] = {0};
    // opt 传 NULL：走默认（Full、garbage=2、compress=1、makeBackup=1、保留原加密）
    const int rc = PdfEdit_Save(m_edit, out.toUtf8().constData(), nullptr,
                                err, PDF_ERROR_BUF_LEN);
    if (!checkEditResult(QStringLiteral("保存"), rc, err)) return;

    // 保存成功后撤销历史清空、IsModified 归零：预览与编辑会话都切到新文件
    m_pdfPath = out;
    if (PdfModule_Preview_Load(m_handle, out.toUtf8().constData(),
                               err, PDF_ERROR_BUF_LEN) == 0) {
        m_previewTemp.reset();
        reopenEditSession(out);
        updatePageInfo();
        statusBar()->showMessage(QStringLiteral("已保存到：%1").arg(out), 4000);
    } else {
        QMessageBox::warning(this, QStringLiteral("预览"),
                             QStringLiteral("保存成功但预览加载失败: %1")
                                 .arg(QString::fromUtf8(err)));
    }
}
