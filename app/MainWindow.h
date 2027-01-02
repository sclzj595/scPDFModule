#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <memory>
#include "scChatPdfEditApi.h"
#include "scChatPdfApi.h"

class QWidget;
class QLabel;
class QLineEdit;
class QShowEvent;
class QTemporaryFile;
class QRectF;

class MainWindow : public QMainWindow
{
	Q_OBJECT
public:
	explicit MainWindow(QWidget *parent = nullptr);
	~MainWindow() override;

protected:
	void showEvent(QShowEvent *event) override;

private slots:
	void openPdf();
	void prevPage();
	void nextPage();
	void zoomIn();
	void zoomOut();
	void searchText();
	// v3 编辑演示：顺时针旋转当前页 90° 并另存为新文件
	void rotateCurrentPageSaveAs();

	// v3 页面管理演示（M2）：作用于内存工作副本，操作后刷新预览，保存另存为才落盘
	void editDeleteCurrentPage();
	void editMoveCurrentPageUp();
	void editMoveCurrentPageDown();
	void editInsertBlankPage();
	void editInsertPdf();
	void editRotateCurrentPage();
	void editExtractCurrentPage();
	void editUndo();
	void editRedo();
	void editRotateAllPages();
	void editSaveAs();

	// v3 查找/标注演示（M4）：作用于内存工作副本，操作后刷新预览
	void editSearchMarkup(int kind);          // kind: 0 高亮 1 下划线 2 删除线 3 波浪线
	void editAddNote();
	void editAddFreeText();
	void editAddInkDemo();
	void editAddShapeDemo(int shape);         // shape: 0 线 1 箭头 2 矩形 3 椭圆
	void editListAnnotations();
	void editDeleteLastAnnotation();

	// v3 内容叠加演示（M5）：文本框 / 图片 / 水印 / 展平 POC / 字体解析状态
	void editAddTextBox();
	void editAddImage();
	void editAddWatermarkText();
	void editAddWatermarkImage();
	void editFlattenAnnotations();
	void editResolveFontInfo();

	// v3 表单/预览联动/工具演示（M6）
	void editListFormFields();
	void editFillFormField();
	void editFlattenForm();
	void editSetTool(int tool);

	// v3 M7：框选脱敏确认（overlay 发出 redactionReady 后执行真实脱敏，1 步 Undo）
	void onEditRedactionReady(int page, const QRectF &rectPage);

private:
	static void onEditChanged(PdfEditHandle hEdit, int reason, void *userData);
	static int onEditProgress(int done, int total, const char *stage, void *userData);
	void attachPreview();
	void updatePageInfo();
	int currentPage0() const;
	bool reopenEditSession(const QString &path);
	void closeEditSession();
	bool ensureEditSession();
	bool refreshPreviewFromEdit();
	bool checkEditResult(const QString &what, int rc, const char *err = nullptr);
	// M7：绑定预览后把内部 overlay 的 redactionReady 接到本窗口（viewer 仅依赖 C API，
	// 因此走对象树查找 + 字符串信号签名，不引入 DLL 内部头）
	void hookOverlayRedactionReady();

	PdfHandle m_handle = nullptr;
	QWidget *m_host = nullptr;
	QLabel *m_pageInfo = nullptr;
	QLineEdit *m_searchEdit = nullptr;
	bool m_attached = false;
	QString m_pdfPath;   // 最近一次打开的 PDF（编辑演示用）
	PdfEditHandle m_edit = nullptr;                    // v3 编辑会话（内存工作副本）
	std::unique_ptr<QTemporaryFile> m_previewTemp;     // 刷新预览用的临时 PDF（保留到下次刷新）
};

#endif // MAINWINDOW_H