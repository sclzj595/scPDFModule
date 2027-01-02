#include "MainWindow.h"

#include <QAction>
#include <QByteArray>
#include <QDir>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QObject>
#include <QRectF>
#include <QShowEvent>
#include <QStatusBar>
#include <QStringList>
#include <QTemporaryFile>
#include <QToolBar>
#include <QVector>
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

	// v3 查找/标注演示菜单（M4 验证入口）：作用于内存工作副本，操作后刷新预览
	QMenu *annotMenu = menuBar()->addMenu(QStringLiteral("标注"));
	auto addAnnotAction = [this, annotMenu](const QString &text, auto &&fn) {
		QAction *a = annotMenu->addAction(text);
		connect(a, &QAction::triggered, this, fn);
	};
	addAnnotAction(QStringLiteral("高亮当前页搜索词"), [this] { editSearchMarkup(0); });
	addAnnotAction(QStringLiteral("下划线当前页搜索词"), [this] { editSearchMarkup(1); });
	addAnnotAction(QStringLiteral("删除线当前页搜索词"), [this] { editSearchMarkup(2); });
	addAnnotAction(QStringLiteral("波浪线当前页搜索词"), [this] { editSearchMarkup(3); });
	annotMenu->addSeparator();
	addAnnotAction(QStringLiteral("添加便签（当前页）"), [this] { editAddNote(); });
	addAnnotAction(QStringLiteral("添加自由文本（当前页）"), [this] { editAddFreeText(); });
	addAnnotAction(QStringLiteral("手绘两笔示例（当前页）"), [this] { editAddInkDemo(); });
	addAnnotAction(QStringLiteral("画线"), [this] { editAddShapeDemo(0); });
	addAnnotAction(QStringLiteral("画箭头"), [this] { editAddShapeDemo(1); });
	addAnnotAction(QStringLiteral("画矩形"), [this] { editAddShapeDemo(2); });
	addAnnotAction(QStringLiteral("画椭圆"), [this] { editAddShapeDemo(3); });
	annotMenu->addSeparator();
	addAnnotAction(QStringLiteral("列出当前页注解"), [this] { editListAnnotations(); });
	addAnnotAction(QStringLiteral("删除当前页最后一个注解"), [this] { editDeleteLastAnnotation(); });

	// v3 内容叠加演示菜单（M5 验证入口）：作用于内存工作副本，操作后刷新预览
	QMenu *contentMenu = menuBar()->addMenu(QStringLiteral("内容"));
	auto addContentAction = [this, contentMenu](const QString &text, auto &&fn) {
		QAction *a = contentMenu->addAction(text);
		connect(a, &QAction::triggered, this, fn);
	};
	addContentAction(QStringLiteral("插入文本框（当前页，沿用原文字体）"), [this] { editAddTextBox(); });
	addContentAction(QStringLiteral("插入图片（当前页）…"), [this] { editAddImage(); });
	contentMenu->addSeparator();
	addContentAction(QStringLiteral("添加文字水印（全部页）"), [this] { editAddWatermarkText(); });
	addContentAction(QStringLiteral("添加图片水印（全部页）…"), [this] { editAddWatermarkImage(); });
	contentMenu->addSeparator();
	addContentAction(QStringLiteral("展平当前页注解（POC，整页栅格化）"), [this] { editFlattenAnnotations(); });
	addContentAction(QStringLiteral("查看当前页原文字体匹配状态"), [this] { editResolveFontInfo(); });

	// v3 表单 / 预览绑定 / 编辑工具演示菜单（M6 验证入口）
	QMenu *formMenu = menuBar()->addMenu(QStringLiteral("表单"));
	formMenu->addAction(QStringLiteral("列出全部表单字段"), this, &MainWindow::editListFormFields);
	formMenu->addAction(QStringLiteral("填写文本/下拉字段…"), this, &MainWindow::editFillFormField);
	formMenu->addAction(QStringLiteral("展平表单（矢量烘焙，一步撤销）"), this, &MainWindow::editFlattenForm);

	QMenu *toolMenu = menuBar()->addMenu(QStringLiteral("工具"));
	auto addToolAction = [this, toolMenu](const QString &text, int tool) {
		QAction *a = toolMenu->addAction(text);
		connect(a, &QAction::triggered, this, [this, tool] { editSetTool(tool); });
	};
	addToolAction(QStringLiteral("选择 / 浏览（NONE）"), 0);
	addToolAction(QStringLiteral("文本选择（SELECT_TEXT）"), 1);
	addToolAction(QStringLiteral("高亮（HIGHLIGHT）"), 2);
	addToolAction(QStringLiteral("下划线（UNDERLINE）"), 3);
	addToolAction(QStringLiteral("删除线（STRIKEOUT）"), 4);
	toolMenu->addSeparator();
	addToolAction(QStringLiteral("框选脱敏（REDACT_RECT，松手确认后永久删除）"), 5);
	addToolAction(QStringLiteral("便签（NOTE）"), 6);
	addToolAction(QStringLiteral("文本框（TEXTBOX）"), 7);
	addToolAction(QStringLiteral("手绘（INK）"), 8);
	addToolAction(QStringLiteral("直线（SHAPE_LINE）"), 9);
	addToolAction(QStringLiteral("矩形（SHAPE_RECT）"), 10);
	addToolAction(QStringLiteral("椭圆（SHAPE_ELLIPSE）"), 11);
	addToolAction(QStringLiteral("插入图片（IMAGE）"), 12);
	addToolAction(QStringLiteral("表单字段（FORM_FIELD，点击切换复选框）"), 13);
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
	// M6：绑定预览（内存重载自动刷新）并注册变更/进度回调
	if (m_handle) {
		PdfEdit_SetAutoPreviewRefresh(m_edit, 1);
		PdfEdit_SetChangedCallback(m_edit, &MainWindow::onEditChanged, this);
		PdfEdit_SetProgressCallback(m_edit, &MainWindow::onEditProgress, this);
		const int brc = PdfEdit_BindPreview(m_edit, m_handle);
		if (brc != PDF_EDIT_OK) {
			statusBar()->showMessage(
				QStringLiteral("预览绑定未启用（rc=%1），刷新回退为明文导出").arg(brc), 5000);
		} else {
			hookOverlayRedactionReady();
		}
	}
	return true;
}

void MainWindow::hookOverlayRedactionReady()
{
	// M7：BindPreview 之后预览控件内部已安装 PdfEditOverlay；它对应 REDACT_RECT 工具松手时发
	// redactionReady(page, rectPage)。viewer 只链接 C API，这里用对象树查找 + 字符串信号签名，
	// 避免把 DLL 内部头（PdfModuleCore.h/PdfEditOverlay.h）拉进可执行文件。
	if (!m_host) return;
	const QList<QObject *> objs = m_host->findChildren<QObject *>();
	for (QObject *o : objs) {
		if (qstrcmp(o->metaObject()->className(), "PdfEditOverlay") != 0) continue;
		disconnect(o, SIGNAL(redactionReady(int,QRectF)), this, SLOT(onEditRedactionReady(int,QRectF)));
		connect(o, SIGNAL(redactionReady(int,QRectF)), this, SLOT(onEditRedactionReady(int,QRectF)));
	}
}

void MainWindow::onEditRedactionReady(int page, const QRectF &rectPage)
{
	if (!m_edit || rectPage.isEmpty()) return;
	const auto ans = QMessageBox::question(this, QStringLiteral("脱敏"),
		QStringLiteral("确认永久删除该区域内容？\npage=%1 rect=(%2,%3,%4,%5)")
			.arg(page).arg(rectPage.x()).arg(rectPage.y())
			.arg(rectPage.width()).arg(rectPage.height()));
	if (ans != QMessageBox::Yes) return;
	PdfEditRect rect{ rectPage.x(), rectPage.y(), rectPage.width(), rectPage.height() };
	const int rc = PdfEdit_RedactRects(m_edit, page, &rect, 1, nullptr);
	if (!checkEditResult(QStringLiteral("框选脱敏"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("已脱敏 page=%1 rect=(%2,%3,%4,%5)")
								 .arg(page).arg(rect.x).arg(rect.y).arg(rect.w).arg(rect.h), 3000);
}

void MainWindow::onEditChanged(PdfEditHandle hEdit, int reason, void *userData)
{
	Q_UNUSED(hEdit);
	MainWindow *self = static_cast<MainWindow *>(userData);
	if (!self) return;
	QString text;
	switch (reason) {
	case 0: text = QStringLiteral("内容已变更（自动刷新预览）"); break;
	case 1: text = QStringLiteral("撤销/重做状态已变化"); break;
	case 2: text = QStringLiteral("选区已变化"); break;
	default: text = QStringLiteral("编辑状态已变化（reason=%1）").arg(reason); break;
	}
	self->statusBar()->showMessage(text, 2500);
}

int MainWindow::onEditProgress(int done, int total, const char *stage, void *userData)
{
	MainWindow *self = static_cast<MainWindow *>(userData);
	if (!self) return 0;
	const QString msg = QStringLiteral("%1 %2/%3")
							.arg(stage && stage[0] ? QString::fromUtf8(stage) : QStringLiteral("处理中"))
							.arg(done).arg(total);
	self->statusBar()->showMessage(msg);
	return 0;   // 演示不主动取消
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

	// M6 复审：优先复用会话自己的预览刷新（内容级走脏页局部重绘、结构变化走明文非子集化重载）；
	// 它与自动刷新防抖共用脏状态，显式刷新会清掉脏标记，定时器不会重复全量刷新。
	const int rc = PdfEdit_RefreshPreview(m_edit);
	if (rc == PDF_EDIT_OK) {
		updatePageInfo();
		return true;
	}
	if (rc != PDF_EDIT_ERR_STATE) {
		char err[PDF_ERROR_BUF_LEN] = {0};
		PdfEdit_LastError(m_edit, err, PDF_ERROR_BUF_LEN);
		checkEditResult(QStringLiteral("刷新预览"), rc, err);
		return false;
	}

	// 仅当预览未绑定（例如 BindPreview 失败）时保留导出回退：去加密明文 + 非子集化避免每次裁剪字体
	PdfEditSaveOptions opt = {};
	opt.h.structSize = static_cast<int>(sizeof(PdfEditSaveOptions));
	opt.h.version = PDF_EDIT_API_VERSION;
	opt.mode = 1;
	opt.garbage = 0;
	opt.compress = 1;
	opt.makeBackup = 0;
	opt.encryptMode = 1;

	char err[PDF_ERROR_BUF_LEN] = {0};
	void *pdfData = nullptr;
	int len = 0;
	const int erc = PdfEdit_ExportBuffer(m_edit, &opt, &pdfData, &len, err, PDF_ERROR_BUF_LEN);
	if (erc != PDF_EDIT_OK) {
		checkEditResult(QStringLiteral("刷新预览"), erc, err);
		return false;
	}

	// M6：直接走内存预览（优先 ReloadFromMemory 保留当前页/缩放/视图模式），不再落临时文件
	int lrc = PdfModule_Preview_ReloadFromMemory(
		m_handle, pdfData, len, err, PDF_ERROR_BUF_LEN);
	if (lrc != 0) {
		// 预览尚未加载过文档时回退 LoadFromMemory
		lrc = PdfModule_Preview_LoadFromMemory(m_handle, pdfData, len, err, PDF_ERROR_BUF_LEN);
	}
	PdfEdit_FreeBuffer(pdfData);
	if (lrc != 0) {
		QMessageBox::warning(this, QStringLiteral("预览"),
							 QStringLiteral("内存预览刷新失败: %1").arg(QString::fromUtf8(err)));
		return false;
	}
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
	if (!checkEditResult(QStringLiteral("删除当前页"), PdfEdit_DeletePages(m_edit, &page, 1))) return;
	refreshPreviewFromEdit();
}

void MainWindow::editMoveCurrentPageUp()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	if (page <= 0) return;
	if (!checkEditResult(QStringLiteral("上移当前页"), PdfEdit_MovePage(m_edit, page, page - 1))) return;
	refreshPreviewFromEdit();
}

void MainWindow::editMoveCurrentPageDown()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	const int count = PdfEdit_GetPageCount(m_edit);
	if (page < 0 || page >= count - 1) return;
	if (!checkEditResult(QStringLiteral("下移当前页"), PdfEdit_MovePage(m_edit, page, page + 1))) return;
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
	if (!checkEditResult(QStringLiteral("插入空白页"), PdfEdit_InsertBlankPage(m_edit, at, w, h))) return;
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
	if (!checkEditResult(QStringLiteral("旋转当前页"), PdfEdit_SetPageRotation(m_edit, page, (rotation + 90) % 360))) return;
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
	if (!checkEditResult(QStringLiteral("开始批量事务"), PdfEdit_BeginBatch(m_edit, "全部页顺时针旋转 90°"))) return;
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

void MainWindow::editSearchMarkup(int kind)
{
	if (!ensureEditSession()) return;
	const QString query = m_searchEdit->text().trimmed();
	if (query.isEmpty()) {
		statusBar()->showMessage(QStringLiteral("先在工具栏搜索框输入要标注的文本"), 3000);
		return;
	}
	const int page = currentPage0();
	char err[PDF_ERROR_BUF_LEN] = {0};
	PdfEditTextHit *hits = nullptr;
	int hitCount = 0;
	int rc = PdfEdit_FindText(m_edit, query.toUtf8().constData(), page, 0,
							  &hits, &hitCount, err, PDF_ERROR_BUF_LEN);
	if (!checkEditResult(QStringLiteral("查找"), rc, err)) return;
	if (hitCount <= 0 || !hits) {
		statusBar()->showMessage(QStringLiteral("当前页未找到：%1").arg(query), 3000);
		return;
	}
	QVector<PdfEditQuad> quads;
	for (int i = 0; i < hitCount; ++i) {
		for (int q = 0; q < hits[i].quadCount; ++q)
			quads.append(hits[i].quads[q]);
	}
	PdfEdit_FreeHits(hits, hitCount);
	if (quads.isEmpty()) return;

	PdfEditAnnotStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	if (kind == 0) { st.color = {255, 255, 0, 255}; st.opacity = 0.5; }
	else           { st.color = {255, 0, 0, 255};   st.opacity = 1.0; }

	rc = PdfEdit_AddTextMarkup(m_edit, page, quads.constData(),
							   static_cast<int>(quads.size()), kind, &st);
	if (!checkEditResult(QStringLiteral("添加文本标记"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("第 %1 页已添加 %2 个文本标记")
								 .arg(page + 1).arg(quads.size()), 3000);
}

void MainWindow::editAddNote()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	const QString text = m_searchEdit->text().trimmed().isEmpty()
							 ? QStringLiteral("便签示例") : m_searchEdit->text().trimmed();
	PdfEditAnnotStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	const PdfEditPoint at{48.0, 48.0};
	const int rc = PdfEdit_AddTextAnnot(m_edit, page, at, text.toUtf8().constData(), &st);
	if (!checkEditResult(QStringLiteral("添加便签"), rc)) return;
	refreshPreviewFromEdit();
}

void MainWindow::editAddFreeText()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	const QString text = m_searchEdit->text().trimmed().isEmpty()
							 ? QStringLiteral("FreeText 示例") : m_searchEdit->text().trimmed();
	PdfEditAnnotStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.fontSizePt = 14.0;
	st.color = {20, 20, 20, 255};
	const PdfEditRect rect{60.0, 90.0, 240.0, 48.0};
	const int rc = PdfEdit_AddFreeText(m_edit, page, rect, text.toUtf8().constData(), &st);
	if (!checkEditResult(QStringLiteral("添加自由文本"), rc)) return;
	refreshPreviewFromEdit();
}

void MainWindow::editAddInkDemo()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	const PdfEditPoint pts[] = {
		{100, 320}, {140, 290}, {180, 320}, {220, 290},   // 第一笔 4 点
		{100, 360}, {180, 380}, {240, 350}                // 第二笔 3 点
	};
	const int starts[] = {0, 4};
	PdfEditAnnotStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.color = {220, 30, 30, 255};
	st.strokeWidthPt = 2.0;
	const int rc = PdfEdit_AddInk(m_edit, page, pts, 7, starts, 2, &st);
	if (!checkEditResult(QStringLiteral("添加手绘"), rc)) return;
	refreshPreviewFromEdit();
}

void MainWindow::editAddShapeDemo(int shape)
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	PdfEditAnnotStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.color = {30, 80, 200, 255};
	st.strokeWidthPt = 2.0;
	PdfEditRect rect{100.0, 420.0, 160.0, 80.0};
	if (shape <= 1) rect = {100.0, 420.0, 160.0, 40.0};   // 斜线/箭头：左上→右下
	const int rc = PdfEdit_AddShape(m_edit, page, shape, rect, &st);
	if (!checkEditResult(QStringLiteral("添加形状"), rc)) return;
	refreshPreviewFromEdit();
}

void MainWindow::editListAnnotations()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	PdfEditAnnotInfo *list = nullptr;
	int count = 0;
	const int rc = PdfEdit_ListAnnotations(m_edit, page, &list, &count);
	if (!checkEditResult(QStringLiteral("列出注解"), rc)) return;
	QStringList lines;
	for (int i = 0; i < count; ++i) {
		lines << QStringLiteral("#%1 type=%2 rect=(%3,%4 %5×%6) %7")
					 .arg(i).arg(list[i].annotType)
					 .arg(list[i].rect.x, 0, 'f', 1).arg(list[i].rect.y, 0, 'f', 1)
					 .arg(list[i].rect.w, 0, 'f', 1).arg(list[i].rect.h, 0, 'f', 1)
					 .arg(list[i].content ? QString::fromUtf8(list[i].content) : QString());
	}
	PdfEdit_FreeAnnotations(list, count);
	QMessageBox::information(this, QStringLiteral("当前页注解"),
							 count > 0 ? lines.join(QLatin1Char('\n'))
									   : QStringLiteral("当前页没有注解"));
}

void MainWindow::editDeleteLastAnnotation()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	PdfEditAnnotInfo *list = nullptr;
	int count = 0;
	const int rc0 = PdfEdit_ListAnnotations(m_edit, page, &list, &count);
	if (!checkEditResult(QStringLiteral("列出注解"), rc0)) return;
	PdfEdit_FreeAnnotations(list, count);
	if (count <= 0) {
		statusBar()->showMessage(QStringLiteral("当前页没有可删除的注解"), 3000);
		return;
	}
	const int rc = PdfEdit_DeleteAnnotation(m_edit, page, count - 1);
	if (!checkEditResult(QStringLiteral("删除注解"), rc)) return;
	refreshPreviewFromEdit();
}

void MainWindow::editAddTextBox()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	PdfEditPageInfo info = {};
	info.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
	info.h.version = PDF_EDIT_API_VERSION;
	if (PdfEdit_GetPageInfo(m_edit, page, &info) != PDF_EDIT_OK) {
		info.widthPt = 595.0;
		info.heightPt = 842.0;
	}
	const QString text = m_searchEdit->text().trimmed().isEmpty()
							 ? QStringLiteral("M5文本框：你好，scPdfCraft")
							 : m_searchEdit->text().trimmed();
	const double w = qMin(320.0, qMax(120.0, info.widthPt - 96.0));
	PdfEditRect rect{48.0, 96.0, w, 72.0};
	PdfEditTextStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.fontPath = "@document";   // 优先复用文档嵌入字体，缺字/未嵌入自动走系统/近似/内置兜底
	st.fontSizePt = 16.0;
	st.color = {20, 20, 20, 255};
	st.alignment = 0;
	st.lineHeight = 1.3;
	st.opacity = 1.0;
	st.autoWrap = 1;
	st.backgroundRgb = -1;
	const int rc = PdfEdit_AddTextBox(m_edit, page, rect, text.toUtf8().constData(), &st);
	if (!checkEditResult(QStringLiteral("添加文本框"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("第 %1 页已插入文本框").arg(page + 1), 3000);
}

void MainWindow::editAddImage()
{
	if (!ensureEditSession()) return;
	const QString path = QFileDialog::getOpenFileName(
		this, QStringLiteral("选择图片"), QString(),
		QStringLiteral("图片 (*.png *.jpg *.jpeg *.jp2);;所有文件 (*)"));
	if (path.isEmpty()) return;
	const int page = currentPage0();
	const QByteArray utf8 = path.toUtf8();
	const PdfEditRect rect{48.0, 200.0, 180.0, 140.0};
	const int rc = PdfEdit_AddImage(m_edit, page, rect, utf8.constData(), 1.0, 1);
	if (!checkEditResult(QStringLiteral("添加图片"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("第 %1 页已插入图片").arg(page + 1), 3000);
}

void MainWindow::editAddWatermarkText()
{
	if (!ensureEditSession()) return;
	PdfEditWatermarkStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditWatermarkStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.text = "内部资料 禁止外传";
	st.fontSizePt = 30.0;
	st.color = {120, 120, 120, 255};
	st.opacity = 0.3;
	st.rotationDeg = -45.0;
	st.tile = 0;
	st.scale = 0.35;
	st.behindContent = 0;
	const int rc = PdfEdit_AddWatermark(m_edit, &st, nullptr, 0);
	if (!checkEditResult(QStringLiteral("添加文字水印"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("已添加文字水印（全部页）"), 3000);
}

void MainWindow::editAddWatermarkImage()
{
	if (!ensureEditSession()) return;
	const QString path = QFileDialog::getOpenFileName(
		this, QStringLiteral("选择水印图片"), QString(),
		QStringLiteral("图片 (*.png *.jpg *.jpeg *.jp2);;所有文件 (*)"));
	if (path.isEmpty()) return;
	const QByteArray utf8 = path.toUtf8();
	PdfEditWatermarkStyle st = {};
	st.h.structSize = static_cast<int>(sizeof(PdfEditWatermarkStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.imgPath = utf8.constData();
	st.opacity = 0.35;
	st.rotationDeg = 0.0;
	st.tile = 0;
	st.scale = 0.25;
	st.behindContent = 0;
	const int rc = PdfEdit_AddWatermark(m_edit, &st, nullptr, 0);
	if (!checkEditResult(QStringLiteral("添加图片水印"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("已添加图片水印（全部页）"), 3000);
}

void MainWindow::editFlattenAnnotations()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	const int rc = PdfEdit_FlattenAnnotations(m_edit, &page, 1, 0);
	if (!checkEditResult(QStringLiteral("展平注解"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(
		QStringLiteral("第 %1 页注解已烘焙进页面（POC 整页栅格化）").arg(page + 1), 3000);
}

void MainWindow::editResolveFontInfo()
{
	if (!ensureEditSession()) return;
	const int page = currentPage0();
	const QString text = m_searchEdit->text().trimmed().isEmpty()
							 ? QStringLiteral("测试文本 ABC 123")
							 : m_searchEdit->text().trimmed();
	PdfEditFontMatchInfo m = {};
	m.h.structSize = static_cast<int>(sizeof(PdfEditFontMatchInfo));
	m.h.version = PDF_EDIT_API_VERSION;
	const int rc = PdfEdit_ResolveTextFont(m_edit, page, nullptr, "@document",
										   text.toUtf8().constData(), &m);
	if (!checkEditResult(QStringLiteral("解析原文字体"), rc)) return;
	const QString msg = QStringLiteral("status=%1（0嵌入 1部分 2系统 3近似 4自定义 5内置）\n"
									   "coversAll=%2 embedded=%3 missing=%4 score=%5\n"
									   "font=%6\n token=%7\n %8")
							.arg(m.status).arg(m.coversAll).arg(m.embedded)
							.arg(m.missingGlyphCount).arg(m.matchScore, 0, 'f', 2)
							.arg(QString::fromUtf8(m.fontName))
							.arg(QString::fromUtf8(m.token))
							.arg(QString::fromUtf8(m.message));
	QMessageBox::information(this, QStringLiteral("字体解析结果"), msg);
}

void MainWindow::editListFormFields()
{
	if (!ensureEditSession()) return;
	PdfEditFormFieldInfo *list = nullptr;
	int count = 0;
	const int rc = PdfEdit_ListFormFields(m_edit, &list, &count);
	if (!checkEditResult(QStringLiteral("列出表单字段"), rc)) return;
	QStringList lines;
	for (int i = 0; i < count; ++i) {
		const PdfEditFormFieldInfo &f = list[i];
		lines << QStringLiteral("[%1] %2  type=%3  page=%4  rect=(%5,%6,%7,%8)  readOnly=%9  值=%10")
					 .arg(i).arg(f.name ? QString::fromUtf8(f.name) : QString())
					 .arg(f.type).arg(f.page < 0 ? QStringLiteral("跨页") : QString::number(f.page + 1))
					 .arg(f.rect.x, 0, 'f', 1).arg(f.rect.y, 0, 'f', 1)
					 .arg(f.rect.w, 0, 'f', 1).arg(f.rect.h, 0, 'f', 1)
					 .arg(f.readOnly ? QStringLiteral("是") : QStringLiteral("否"))
					 .arg(f.value ? QString::fromUtf8(f.value) : QString());
	}
	PdfEdit_FreeFormFields(list, count);
	QMessageBox::information(this, QStringLiteral("表单字段"),
							 count > 0 ? lines.join(QStringLiteral("\n"))
									   : QStringLiteral("当前文档没有表单字段"));
}

void MainWindow::editFillFormField()
{
	if (!ensureEditSession()) return;
	PdfEditFormFieldInfo *list = nullptr;
	int count = 0;
	const int rc = PdfEdit_ListFormFields(m_edit, &list, &count);
	if (!checkEditResult(QStringLiteral("列出表单字段"), rc)) return;
	QString defaultName;
	for (int i = 0; i < count; ++i) {
		if (!list[i].readOnly && (list[i].type == 0 || list[i].type == 3)) {
			defaultName = QString::fromUtf8(list[i].name ? list[i].name : "");
			break;
		}
	}
	PdfEdit_FreeFormFields(list, count);
	if (count <= 0) {
		QMessageBox::information(this, QStringLiteral("表单"), QStringLiteral("当前文档没有表单字段"));
		return;
	}
	bool ok = false;
	const QString name = QInputDialog::getText(
		this, QStringLiteral("填写表单字段"), QStringLiteral("字段名（全限定名）："),
		QLineEdit::Normal, defaultName, &ok);
	if (!ok || name.trimmed().isEmpty()) return;
	const QString value = QInputDialog::getText(
		this, QStringLiteral("填写表单字段"), QStringLiteral("新值："),
		QLineEdit::Normal, QString(), &ok);
	if (!ok) return;
	const int src = PdfEdit_SetFormFieldValue(m_edit, name.trimmed().toUtf8().constData(),
											  value.toUtf8().constData());
	if (!checkEditResult(QStringLiteral("设置表单字段"), src)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("字段 %1 已更新为 %2").arg(name, value), 3000);
}

void MainWindow::editFlattenForm()
{
	if (!ensureEditSession()) return;
	const int rc = PdfEdit_FlattenForm(m_edit, 0);
	if (!checkEditResult(QStringLiteral("展平表单"), rc)) return;
	refreshPreviewFromEdit();
	statusBar()->showMessage(QStringLiteral("表单已矢量烘焙并移除 AcroForm"), 3000);
}

void MainWindow::editSetTool(int tool)
{
	if (!ensureEditSession()) return;
	const int rc = PdfEdit_SetTool(m_edit, tool, nullptr);
	if (!checkEditResult(QStringLiteral("切换编辑工具"), rc)) return;
	statusBar()->showMessage(QStringLiteral("当前编辑工具：%1").arg(PdfEdit_GetTool(m_edit)), 3000);
}
