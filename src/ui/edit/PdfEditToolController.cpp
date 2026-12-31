#include "PdfEditToolController.h"

PdfEditToolController::PdfEditToolController(QObject *parent)
	: QObject(parent)
{
	m_style = PdfEditAnnotStyle{};
	m_style.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	m_style.h.version = PDF_EDIT_API_VERSION;
}

PdfEditToolController::~PdfEditToolController() = default;

void PdfEditToolController::setTool(int tool)
{
	setTool(tool, m_style);
}

void PdfEditToolController::setTool(int tool, const PdfEditAnnotStyle &style)
{
	if (!isValidTool(tool)) return;
	m_tool = tool;
	m_style = style;
	m_style.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	m_style.h.version = PDF_EDIT_API_VERSION;
	emit toolChanged(m_tool);
}
