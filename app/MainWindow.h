#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include "scChatPdfApi.h"

class QWidget;
class QLabel;
class QLineEdit;
class QShowEvent;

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

private:
    void attachPreview();
    void updatePageInfo();

    PdfHandle m_handle = nullptr;
    QWidget *m_host = nullptr;
    QLabel *m_pageInfo = nullptr;
    QLineEdit *m_searchEdit = nullptr;
    bool m_attached = false;
};

#endif // MAINWINDOW_H
