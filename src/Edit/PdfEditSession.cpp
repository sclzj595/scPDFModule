#include "PdfEditSession.h"
#include "PdfEditSave.h"

#include "muPDF/MuPdfErrorMap.h"

#include <QFile>
#include <QThread>
#include <QTimer>

#include <mupdf/pdf.h>

#include <algorithm>
#include <cstdlib>

namespace scpdf {

namespace {

// 元数据键 → Info 字典标准键
bool metadataKeyName(const QString &key, pdf_obj **out)
{
	const QString k = key.trimmed().toLower();
	if (k == QLatin1String("title"))          { *out = PDF_NAME(Title);    return true; }
	if (k == QLatin1String("author"))         { *out = PDF_NAME(Author);   return true; }
	if (k == QLatin1String("subject"))        { *out = PDF_NAME(Subject);  return true; }
	if (k == QLatin1String("keywords"))       { *out = PDF_NAME(Keywords); return true; }
	if (k == QLatin1String("creator"))        { *out = PDF_NAME(Creator);  return true; }
	if (k == QLatin1String("producer"))       { *out = PDF_NAME(Producer); return true; }
	return false;
}

int formSetErrorCode(FormSetStatus st)
{
	switch (st) {
		case FormSetNotFound:     return PDF_EDIT_ERR_INVALID_ARG;
		case FormSetReadOnly:     return PDF_EDIT_ERR_PERMISSION;
		case FormSetUnsupported:  return PDF_EDIT_ERR_UNSUPPORTED;
		case FormSetInvalidValue: return PDF_EDIT_ERR_INVALID_ARG;
		default:                  return PDF_EDIT_ERR_INTERNAL;
	}
}

} // namespace

PdfEditSession::PdfEditSession()
{
}

PdfEditSession::~PdfEditSession()
{
	close();
}

bool PdfEditSession::fail(int code, const QString &msg, QString &err)
{
	m_lastCode = code;
	m_lastMsg = msg;
	err = msg;
	return false;
}

bool PdfEditSession::runMuOp(const std::function<bool(std::string &)> &op, std::string &opErr)
{
	fz_context *c = m_ctx.get();
	bool ok = false;
	fz_var(ok);
	fz_try(c) {
		ok = op(opErr);
	}
	fz_catch(c) {
		const char *m = fz_caught_message(c);
		opErr = m ? m : "";
		ok = false;
	}
	return ok;
}

bool PdfEditSession::abortMutation(bool cancelled, const QList<QByteArray> &redoKeep, const QString &what,
								   const QString &cancelMsg, const std::string &opErr, int failCode, QString &err)
{
	rollbackFailedMutation();
	m_redo = redoKeep;
	if (cancelled) return fail(PDF_EDIT_ERR_CANCELLED, cancelMsg, err);
	const QString msg = opErr.empty() ? QStringLiteral("%1失败").arg(what)
									  : QStringLiteral("%1失败: %2").arg(what, QString::fromUtf8(opErr.c_str()));
	return fail(failCode, msg, err);
}

void PdfEditSession::trimHistoryStack(QList<QByteArray> &stack)
{
	while (stack.size() > m_maxSteps) stack.removeFirst();
	if (m_maxSnapshotBytes <= 0) return;
	qint64 total = 0;
	for (const QByteArray &snap : stack) total += snap.size();
	// 至少保留最近 1 步：预算再小也要让刚发生的修改可撤销
	while (stack.size() > 1 && total > m_maxSnapshotBytes) {
		total -= stack.first().size();
		stack.removeFirst();
	}
}

void PdfEditSession::setHistoryLimit(int maxSteps, int maxSnapshotBytes)
{
	if (maxSteps > 0) setMaxSteps(maxSteps);
	m_maxSnapshotBytes = (maxSnapshotBytes < 0) ? 0 : static_cast<qint64>(maxSnapshotBytes);
	trimHistoryStack(m_undo);   // 调小预算立即裁剪已有历史（FIFO）
	trimHistoryStack(m_redo);
}

bool PdfEditSession::enterLongTask(QString &err)
{
	if (m_busy) {
		return fail(PDF_EDIT_ERR_BUSY, QStringLiteral("会话正忙：已有长任务在执行"), err);
	}
	m_busy = true;
	return true;
}

bool PdfEditSession::setPasswords(const char *userPassword, const char *ownerPassword,
								  unsigned int permissions, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	const QByteArray owner = ownerPassword ? QByteArray(ownerPassword) : QByteArray();
	const QByteArray user = userPassword ? QByteArray(userPassword) : QByteArray();
	if (owner.isEmpty()) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("ownerPassword 不能为空（PDF 权限设置需要所有者密码）"), err);
	}
	if (owner.size() > 127 || user.size() > 127) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("密码过长（UTF-8 最长 127 字节）"), err);
	}
	// 独立生效：不改当前工作副本，登记“后续 KEEP（encryptMode=0）保存/导出按此重设 AES-256 加密”
	m_baselineReencrypted = true;
	m_sourceEncrypted = true;
	m_baselineUserPwd = user;
	m_baselineOwnerPwd = owner;
	m_baselinePermissions = permissions;
	return doneOk(err);
}

void PdfEditSession::closeDoc()
{
	if (m_doc) {
		// M5：字体缓存持有 pdf_obj*，必须先于 pdf_document 释放
		m_fonts.resetDocument(m_ctx.get());
		fz_drop_document(m_ctx.get(), reinterpret_cast<fz_document *>(m_doc));
		m_doc = nullptr;
	}
	if (m_stream) {
		fz_drop_stream(m_ctx.get(), m_stream);
		m_stream = nullptr;
	}
	// 流/文档已释放，缓冲可以安全清空
	m_currentData = QByteArray();
	m_pageCount = 0;
	m_documentEncrypted = false;
}

void PdfEditSession::close()
{
	unbindPreview();
	m_previewCleanup = nullptr;
	m_batchChanged = false;
	closeDoc();
	m_undo.clear();
	m_redo.clear();
	m_inBatch = false;
	m_modified = false;
	m_documentEncrypted = false;
	m_sourceEncrypted = false;
	m_baselineReencrypted = false;
	m_baselineUserPwd.clear();
	m_baselineOwnerPwd.clear();
	m_baselinePermissions = PDF_EDIT_PERM_DEFAULT;
	m_baseline = QByteArray();
	clearPreviewDirty();
	m_batchChanged = false;
	markOk();
}

bool PdfEditSession::replaceDocFromData(const QByteArray &data, bool needAuth, QString &err)
{
	fz_context *c = m_ctx.get();

	// 先释放旧文档/旧流，再更新被流引用的字节缓冲
	closeDoc();
	m_lastOptimizeKey.clear();

	fz_stream *stm = nullptr;
	pdf_document *doc = nullptr;
	int failed = 0;
	fz_var(stm);
	fz_var(doc);

	fz_try(c) {
		stm = fz_open_memory(c, reinterpret_cast<const unsigned char *>(data.constData()),
							 static_cast<size_t>(data.size()));
		doc = pdf_open_document_with_stream(c, stm);
	}
	fz_catch(c) {
		failed = 1;
		const PdfError pe = caughtMuPdfError(c, PdfErrorCode::OpenFailed, "pdf-open");
		err = pe.message;
	}

	if (failed || !doc) {
		if (stm) fz_drop_stream(c, stm);
		return fail(PDF_EDIT_ERR_CORRUPT,
					err.isEmpty() ? QStringLiteral("不是有效的PDF文件") : err, err);
	}

	int needs = 0;
	failed = 0;
	fz_var(needs);
	fz_var(failed);
	fz_try(c) {
		needs = pdf_needs_password(c, doc);
	}
	fz_catch(c) {
		failed = 1;
	}
	if (failed) {
		fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
		fz_drop_stream(c, stm);
		return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("读取文档状态失败"), err);
	}
	if (needAuth) {
		int accepted = 0;
		int canEdit = 1;
		failed = 0;
		fz_var(accepted);
		fz_var(canEdit);
		fz_var(failed);

		if (needs) {
			if (m_password.isEmpty()) {
				fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
				fz_drop_stream(c, stm);
				return fail(PDF_EDIT_ERR_PASSWORD, QStringLiteral("文档需要密码"), err);
			}
			const QByteArray pwd = m_password.toUtf8();
			accepted = 0;
			failed = 0;
			fz_try(c) {
				accepted = pdf_authenticate_password(c, doc, pwd.constData());
			}
			fz_catch(c) {
				failed = 1;
			}
			if (failed || !accepted) {
				fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
				fz_drop_stream(c, stm);
				return fail(PDF_EDIT_ERR_BAD_PASSWORD,
							failed ? QStringLiteral("密码认证失败") : QStringLiteral("密码错误"), err);
			}
		}

		// 无编辑权限直接拒绝（权限禁止不是可回退错误）
		canEdit = 1;
		fz_try(c) {
			canEdit = pdf_has_permission(c, doc, FZ_PERMISSION_EDIT);
		}
		fz_catch(c) {
			canEdit = 1;    // 无法判定时放行，保存阶段再拦
		}
		if (!canEdit) {
			fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
			fz_drop_stream(c, stm);
			return fail(PDF_EDIT_ERR_PERMISSION, QStringLiteral("文档权限不允许编辑"), err);
		}
	}
	// 认证前后 pdf_needs_password 都为 1（加密文档），统一记录当前工作副本是否加密；
	// 重载明文快照（needAuth=false）时会更新为 0，不能只在 needAuth 分支赋值。
	m_documentEncrypted = (needs != 0);

	// 接管：文档内部另持有流的引用，这份 m_stream 引用最后释放
	m_doc = doc;
	m_stream = stm;
	m_currentData = data;   // fz_open_memory 引用该缓冲，必须保持存活

	int pages = 0;
	failed = 0;
	fz_var(pages);
	fz_var(failed);
	fz_try(c) {
		pages = fz_count_pages(c, reinterpret_cast<fz_document *>(m_doc));
	}
	fz_catch(c) {
		failed = 1;
	}
	if (failed || pages <= 0) {
		closeDoc();
		return fail(PDF_EDIT_ERR_CORRUPT, QStringLiteral("文档页数错误"), err);
	}
	m_pageCount = pages;
	return true;
}

bool PdfEditSession::open(const QString &path, const QString &password, QString &err)
{
	close();
	m_password = password;
	markOk();

	if (!m_ctx.valid()) return fail(PDF_EDIT_ERR_OOM, QStringLiteral("fz_new_context 失败"), err);

	// 文件读取走 Qt（中文/宽字符路径稳定），字节交给 MuPDF 内存流
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) return fail(PDF_EDIT_ERR_IO, QStringLiteral("无法读取文件: %1").arg(f.errorString()), err);
	const QByteArray fileData = f.readAll();
	f.close();
	if (fileData.isEmpty()) return fail(PDF_EDIT_ERR_IO, QStringLiteral("文件为空或读取失败"), err);

	m_baseline = fileData;
	if (!replaceDocFromData(fileData, /*needAuth=*/true, err)) {
		// close() 会清 lastCode/lastMsg，先保存再恢复，保证桥接层拿到真实错误码
		const int code = m_lastCode;
		const QString msg = m_lastMsg;
		close();
		m_lastCode = code;
		m_lastMsg = msg;
		return false;
	}

	m_undo.clear();
	m_redo.clear();
	m_modified = false;
	m_sourceEncrypted = m_documentEncrypted;
	return true;
}

bool PdfEditSession::getPageInfo(int page, PdfEditPageInfo &out, QString &err)
{
	if (!requireOpen(err)) return false;
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page), err);

	out.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
	out.h.version = PDF_EDIT_API_VERSION;
	out.rotation = 0;
	out.widthPt = 0.0;
	out.heightPt = 0.0;
	out.cropX = out.cropY = out.cropWPt = out.cropHPt = 0.0;
	out.mediaX = out.mediaY = out.mediaWPt = out.mediaHPt = 0.0;

	fz_context *c = m_ctx.get();

	// 显示尺寸（含旋转与 CropBox）
	fz_page *pg = nullptr;
	int failed = 0;
	fz_var(pg);
	fz_try(c) {
		pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), page);
		const fz_rect b = fz_bound_page(c, pg);
		out.widthPt = static_cast<double>(b.x1 - b.x0);
		out.heightPt = static_cast<double>(b.y1 - b.y0);
	}
	fz_always(c) {
		if (pg) fz_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = 1;
	}
	if (failed) return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("读取页面信息失败"), err);

	// /Rotate、CropBox、MediaBox（MediaBox 为用户空间坐标）
	int failedRot = 0;
	fz_try(c) {
		pdf_obj *po = pdf_lookup_page_obj(c, m_doc, page);
		if (po) {
			int r = pdf_dict_get_inheritable_int(c, po, PDF_NAME(Rotate));
			r = ((r % 360) + 360) % 360;
			out.rotation = (r == 90 || r == 180 || r == 270) ? r : 0;

			const fz_rect media = pdf_dict_get_inheritable_rect(c, po, PDF_NAME(MediaBox));
			if (media.x0 < media.x1 && media.y0 < media.y1) {
				out.mediaX = static_cast<double>(media.x0);
				out.mediaY = static_cast<double>(media.y0);
				out.mediaWPt = static_cast<double>(media.x1 - media.x0);
				out.mediaHPt = static_cast<double>(media.y1 - media.y0);
			}

			const fz_rect crop = pdf_dict_get_inheritable_rect(c, po, PDF_NAME(CropBox));
			if (crop.x0 < crop.x1 && crop.y0 < crop.y1) {
				out.cropX = static_cast<double>(crop.x0);
				out.cropY = static_cast<double>(crop.y0);
				out.cropWPt = static_cast<double>(crop.x1 - crop.x0);
				out.cropHPt = static_cast<double>(crop.y1 - crop.y0);
			}
		}
	}
	fz_catch(c) {
		failedRot = 1;
	}
	if (failedRot) return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("读取页面属性失败"), err);
	return true;
}

PdfEditSaveOptions PdfEditSession::snapshotOptions() const
{
	PdfEditSaveOptions o = pdfEditDefaultSaveOptions();
	o.encryptMode = 1;      // 去加密：快照为明文，重载无需密码
	o.garbage = 0;          // 忠实保留对象，不做回收
	o.makeBackup = 0;       // 快照不落盘
	return o;
}

bool PdfEditSession::snapshotBeforeMutation(QString &err)
{
	// 任何内容修改后，上次 Optimize 的幂等指纹失效
	m_lastOptimizeKey.clear();
	// 事务内合并为一步撤销：只在 beginBatch 时压一次起点快照，中间修改不再压栈/清重做
	if (m_inBatch) return true;
	QByteArray snap;
	if (!serializeCurrent(snapshotOptions(), snap, err)) {
		return false;   // serializeCurrent 已写 lastCode/lastMsg
	}
	m_undo.append(snap);
	trimHistoryStack(m_undo);
	m_redo.clear();
	return true;
}

bool PdfEditSession::setPageRotation(int page, int degrees, QString &err)
{
	if (!requireOpen(err)) return false;
	if (degrees != 0 && degrees != 90 && degrees != 180 && degrees != 270) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rotation 只能是 0/90/180/270，当前: %1").arg(degrees), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page), err);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	fz_try(c) {
		pdf_obj *po = pdf_lookup_page_obj(c, m_doc, page);
		if (!po) {
			failed = 1;
		} else {
			pdf_dict_put_int(c, po, PDF_NAME(Rotate), degrees);
		}
	}
	fz_catch(c) {
		failed = 1;
	}

	if (failed) {
		// 修改未生效：回滚快照并恢复事务/预览状态（事务内回滚到事务起点并结束事务）
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					QStringLiteral("写入页旋转失败（page=%1）").arg(page), err);
	}
	markStructureModified();
	return true;
}

bool PdfEditSession::setMetadata(const QString &key, const QString &value, QString &err)
{
	if (!requireOpen(err)) return false;

	pdf_obj *nameKey = nullptr;
	if (!metadataKeyName(key, &nameKey)) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("不支持的元数据键: %1（支持 title/author/subject/keywords/creator/producer）").arg(key), err);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	fz_try(c) {
		pdf_obj *trailer = pdf_trailer(c, m_doc);
		pdf_obj *info = pdf_dict_gets(c, trailer, "Info");
		if (!info) {
			info = pdf_new_dict(c, m_doc, 8);
			pdf_dict_put(c, trailer, PDF_NAME(Info), info);
			pdf_drop_obj(c, info);
		}
		if (value.isEmpty()) {
			pdf_dict_del(c, info, nameKey);
		} else {
			const QByteArray utf8 = value.toUtf8();
			pdf_obj *s = pdf_new_text_string(c, utf8.constData());  // 自动编码 UTF-16BE
			pdf_dict_put(c, info, nameKey, s);
			pdf_drop_obj(c, s);
		}
	}
	fz_catch(c) {
		failed = 1;
	}

	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("写入元数据失败"), err);
	}
	// 元数据不影响页面外观：照常发变更回调/记号，但不触发预览重绘
	markModifiedInternal(-2, false);
	return true;
}

bool PdfEditSession::serializeCurrent(const PdfEditSaveOptions &opt, QByteArray &out, QString &err, bool subsetFonts)
{
	if (!requireOpen(err)) return false;
	// 加密语义：encryptMode=0（KEEP）保留“基线/原文档”的加密状态。
	// 若原文档加密、当前工作副本却是明文（undo/redo/cancelBatch/失败回滚重载明文快照后），
	// 原密码/权限已不可恢复，必须显式报错而不是静默输出明文。
	// 反过来说，基线已为明文时即使工作副本仍带旧加密，也要显式转成去加密，避免 KEEP 误输出加密。
	PdfEditSaveOptions effOpt = opt;
	if (effOpt.encryptMode != 1 && effOpt.encryptMode != 2) effOpt.encryptMode = 0;
	if (effOpt.encryptMode == 0) {
		if (m_baselineReencrypted) {
			// 上次显式重设加密保存成功：KEEP 按该次保存的密码/权限重新加密输出，
			// 即使工作副本仍是旧密文或明文快照，也不再沿用旧密码/报 STATE
			effOpt.encryptMode = 2;
			effOpt.userPassword = m_baselineUserPwd.isEmpty() ? nullptr : m_baselineUserPwd.constData();
			effOpt.ownerPassword = m_baselineOwnerPwd.isEmpty() ? nullptr : m_baselineOwnerPwd.constData();
			effOpt.permissions = m_baselinePermissions;
		} else {
			if (m_sourceEncrypted && !m_documentEncrypted) {
				return fail(PDF_EDIT_ERR_STATE,
							QStringLiteral("原文档/上次保存已加密，当前工作副本为明文（撤销/重做/回滚或重设加密后无法保留原密码）；"
										   "请将 encryptMode 设为 1 去加密或 2 重设密码"),
							err);
			}
			if (!m_sourceEncrypted) effOpt.encryptMode = 1;
		}
	}
	// M4：保存/快照前对有注解的页统一生成/刷新 appearance（pdf_update_page）
	if (!updateAnnotationAppearances(err)) return false;
	fz_context *c = m_ctx.get();
	if (subsetFonts) {
		// M5：保存/导出时对字体做子集化。
		// 不直接在工作文档上裁字体（undo/redo 还要继续编辑），而是：
		//   1) 明文序列化工作文档 → 临时 pdf_document（不触及原工作副本）
		//   2) pdf_subset_fonts 扫描全篇（原文字 + 新增文字）重新生成合并子集
		//   3) 用规范化后的 effOpt 从临时文档写出最终字节
		// 保留原加密（effOpt.encryptMode==0 且工作副本加密）时跳过：明文重开会丢原密码/权限。
		const bool keepEncrypted = (effOpt.encryptMode == 0);
		if (!keepEncrypted) {
			PdfEditSaveOptions midOpt = pdfEditDefaultSaveOptions();
			midOpt.mode = 1;            // 中间文档统一全量，避免 Incremental 依赖原文件
			midOpt.garbage = 0;         // 忠实保留对象，供二次写出
			midOpt.compress = 1;
			midOpt.compressImages = 0;
			midOpt.compressFonts = 0;
			midOpt.makeBackup = 0;
			midOpt.encryptMode = 1;     // 明文：无需密码即可重开
			midOpt.preserveMetadata = 1;

			QByteArray mid;
			QString midErr;
			bool subsetOk = false;
			if (pdfEditSerialize(c, m_doc, midOpt, mid, midErr)) {
				fz_stream *stm = nullptr;
				pdf_document *tmp = nullptr;
				int failed = 0;
				fz_var(stm);
				fz_var(tmp);
				fz_var(failed);
				fz_try(c) {
					stm = fz_open_memory(c, reinterpret_cast<const unsigned char *>(mid.constData()),
										 static_cast<size_t>(mid.size()));
					tmp = pdf_open_document_with_stream(c, stm);
					if (tmp) {
						pdf_subset_fonts(c, tmp, 0, nullptr);
					} else {
						failed = 1;
					}
				}
				fz_catch(c) {
					failed = 1;
				}
				if (!failed && tmp) {
					PdfEditSaveOptions finalOpt = effOpt;
					if (finalOpt.mode == 2) {
						finalOpt.mode = 1;   // 子集化重写后的临时文档不走增量
					}
					QByteArray subsetOut;
					QString subsetErr;
					if (pdfEditSerialize(c, tmp, finalOpt, subsetOut, subsetErr)) {
						out = subsetOut;
						subsetOk = true;
					}
				}
				if (tmp) fz_drop_document(c, reinterpret_cast<fz_document *>(tmp));
				if (stm) fz_drop_stream(c, stm);
			}
			if (subsetOk) {
				err.clear();
				return true;
			}
			// 子集化失败（例如损坏字体/特殊结构）自动回退直接序列化，保证保存不失败
		}
	}
	err.clear();
	if (!pdfEditSerialize(c, m_doc, effOpt, out, err)) return fail(PDF_EDIT_ERR_INTERNAL, err, err);
	return true;
}

bool PdfEditSession::saveToFile(const QString &path, const PdfEditSaveOptions &opt, QString &err)
{
	// 事务进行中禁止保存：Save 会清空撤销栈，与未提交事务冲突
	if (m_inBatch) return fail(PDF_EDIT_ERR_BUSY, QStringLiteral("事务进行中，请先 EndBatch 或 CancelBatch"), err);
	if (!enterLongTask(err)) return false;
	struct LongTaskRelease { PdfEditSession *s; ~LongTaskRelease() { s->leaveLongTask(); } } release{ this };
	// 进度取消：开始前与写盘前各检查一次，取消不会触碰目标文件
	if (progressCancelled(0, 3, "save")) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("保存已取消"), err);
	}
	QByteArray data;
	if (!serializeCurrent(opt, data, err, /*subsetFonts=*/true)) return false;
	if (progressCancelled(2, 3, "write")) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("保存已取消"), err);
	}
	// 写盘前最后一次取消检查（3/3 同样走取消回调，取消时不会落盘）
	if (progressCancelled(3, 3, "save")) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("保存已取消"), err);
	}
	if (!pdfEditAtomicWrite(path, data, opt.makeBackup != 0, err)) return fail(PDF_EDIT_ERR_IO, err, err);
	// 保存成功：历史重置、基线更新（保存后的状态即新基线）
	m_undo.clear();
	m_redo.clear();
	m_baseline = data;
	m_modified = false;
	// 记录最新基线加密状态：显式重设加密→true 并记住密码/权限；去加密→false 并清除记录；
	// KEEP 仅在原文档/工作副本均加密或上次显式重设加密时保持 true
	if (opt.encryptMode == 2) {
		m_sourceEncrypted = true;
		m_baselineReencrypted = true;
		m_baselineUserPwd = opt.userPassword ? QByteArray(opt.userPassword) : QByteArray();
		m_baselineOwnerPwd = opt.ownerPassword ? QByteArray(opt.ownerPassword) : QByteArray();
		m_baselinePermissions = opt.permissions;
	} else if (opt.encryptMode == 1) {
		m_sourceEncrypted = false;
		m_baselineReencrypted = false;
		m_baselineUserPwd.clear();
		m_baselineOwnerPwd.clear();
		m_baselinePermissions = PDF_EDIT_PERM_DEFAULT;
	} else if (m_baselineReencrypted) {
		m_sourceEncrypted = true;
	} else {
		m_sourceEncrypted = (m_sourceEncrypted && m_documentEncrypted);
	}
	return true;
}

bool PdfEditSession::undo()
{
	QString err;
	if (!valid()) {
		fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
		return false;
	}
	if (m_inBatch) {
		fail(PDF_EDIT_ERR_BUSY, QStringLiteral("事务进行中，不能撤销"), err);
		return false;
	}
	// M7：宿主回调（Changed/Progress）内重入撤销会打断正在进行的修改/快照，统一按忙处理
	if (inCallback()) {
		fail(PDF_EDIT_ERR_BUSY, QStringLiteral("回调执行中，不能重入撤销"), err);
		return false;
	}
	if (m_undo.isEmpty()) {
		fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有可撤销的操作"), err);
		return false;
	}

	// 当前状态压入重做栈
	QByteArray cur;
	if (!serializeCurrent(snapshotOptions(), cur, err)) return false;

	const QByteArray target = m_undo.takeLast();
	m_redo.append(cur);
	trimHistoryStack(m_redo);

	if (!replaceDocFromData(target, /*needAuth=*/false, err)) {
		return false;
	}
	// 撤销到底（undo 空了）就回到了基线状态
	m_modified = !m_undo.isEmpty();
	invalidatePreviewAll(true);
	notifyChanged(1);
	schedulePreviewRefresh();
	return true;
}

bool PdfEditSession::redo()
{
	QString err;
	if (!valid()) {
		fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
		return false;
	}
	if (m_inBatch) {
		fail(PDF_EDIT_ERR_BUSY, QStringLiteral("事务进行中，不能重做"), err);
		return false;
	}
	if (inCallback()) {
		fail(PDF_EDIT_ERR_BUSY, QStringLiteral("回调执行中，不能重入重做"), err);
		return false;
	}
	if (m_redo.isEmpty()) {
		fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有可重做的操作"), err);
		return false;
	}

	QByteArray cur;
	if (!serializeCurrent(snapshotOptions(), cur, err)) return false;

	const QByteArray target = m_redo.takeLast();
	m_undo.append(cur);
	trimHistoryStack(m_undo);

	if (!replaceDocFromData(target, /*needAuth=*/false, err)) {
		return false;
	}
	m_modified = true;
	invalidatePreviewAll(true);
	notifyChanged(1);
	schedulePreviewRefresh();
	return true;
}

bool PdfEditSession::openFromMemory(const QByteArray &data, const QString &password, QString &err)
{
	close();
	m_password = password;
	markOk();

	if (!m_ctx.valid()) return fail(PDF_EDIT_ERR_OOM, QStringLiteral("fz_new_context 失败"), err);
	if (data.isEmpty()) return fail(PDF_EDIT_ERR_IO, QStringLiteral("内存数据为空"), err);

	// 基线保留原始字节；replaceDocFromData 把 data 赋给 m_currentData，fz_open_memory 引用的缓冲保持存活
	m_baseline = data;
	if (!replaceDocFromData(data, /*needAuth=*/true, err)) {
		const int code = m_lastCode;
		const QString msg = m_lastMsg;
		close();
		m_lastCode = code;
		m_lastMsg = msg;
		return false;
	}

	m_undo.clear();
	m_redo.clear();
	m_inBatch = false;
	m_modified = false;
	m_sourceEncrypted = m_documentEncrypted;
	return true;
}

bool PdfEditSession::beginBatch(const char *name, QString &err)
{
	if (!requireOpen(err)) return false;
	if (m_inBatch) return fail(PDF_EDIT_ERR_STATE, QStringLiteral("已有进行中的事务"), err);

	// 事务开始：压一份起点快照；事务内的修改由 snapshotBeforeMutation 守卫合并为一步撤销
	if (!snapshotBeforeMutation(err)) return false;
	m_inBatch = true;
	m_batchChanged = false;
	(void)name;     // 事务名预留：当前只由调用方自标识，不入库
	return true;
}

bool PdfEditSession::endBatch(QString &err)
{
	if (!requireOpen(err)) return false;
	if (!m_inBatch) return fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有进行中的事务"), err);
	m_inBatch = false;
	if (m_batchChanged) {
		m_batchChanged = false;
		notifyChanged(0);
		if (m_previewDirty) schedulePreviewRefresh();
	}
	err.clear();
	return true;
}

bool PdfEditSession::cancelBatch(QString &err)
{
	if (!requireOpen(err)) return false;
	if (!m_inBatch) return fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有进行中的事务"), err);
	m_inBatch = false;

	// 弹出事务起点快照并重载，等价于回滚到 BeginBatch 之前
	if (m_undo.isEmpty()) return fail(PDF_EDIT_ERR_STATE, QStringLiteral("事务快照缺失"), err);
	const QByteArray target = m_undo.takeLast();
	m_redo.clear();
	if (!replaceDocFromData(target, /*needAuth=*/false, err)) {
		return false;
	}
	m_modified = !m_undo.isEmpty();
	m_batchChanged = false;
	invalidatePreviewAll(true);
	notifyChanged(0);
	schedulePreviewRefresh();
	return true;
}

bool PdfEditSession::refreshPageCount()
{
	if (!m_doc) {
		m_lastCode = PDF_EDIT_ERR_NOT_OPEN;
		m_lastMsg = QStringLiteral("会话未打开");
		return false;
	}

	fz_context *c = m_ctx.get();
	int pages = 0;
	int failed = 0;
	fz_var(pages);
	fz_try(c) {
		pages = pdf_count_pages(c, m_doc);
	}
	fz_catch(c) {
		failed = 1;
	}
	if (failed || pages < 1) {
		m_lastCode = PDF_EDIT_ERR_INTERNAL;
		m_lastMsg = QStringLiteral("重新读取页数失败");
		return false;
	}
	m_pageCount = pages;
	return true;
}


// ============================================================================
// M6：表单字段 / 编辑态渲染 / 预览联动 / 工具 / 回调
// ============================================================================
bool PdfEditSession::listFormFields(std::vector<FormFieldRecord> &out, QString &err)
{
	out.clear();
	if (!requireOpen(err)) return false;

	std::string opErr;
	std::vector<FormFieldRecord> list;
	const bool ok = formListFields(m_ctx.get(), m_doc, list, opErr);
	if (!ok) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					opErr.empty() ? QStringLiteral("读取表单字段失败")
								  : QString::fromUtf8(opErr.c_str()), err);
	}
	out.swap(list);
	err.clear();
	markOk();
	return true;
}

bool PdfEditSession::setFormFieldValue(const QString &fieldName, const QString &value, QString &err)
{
	if (!requireOpen(err)) return false;
	if (fieldName.trimmed().isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("字段名不能为空"), err);

	const std::string nameUtf8 = fieldName.toUtf8().toStdString();
	const std::string valueUtf8 = value.toUtf8().toStdString();
	std::string opErr;
	fz_context *c = m_ctx.get();

	// 字段级预校验（不存在/只读/签名/非法值）不修改文档，放在拍快照之前：
	// 纯校验失败不得清空 redo，也不得结束进行中的事务批次
	FormSetStatus pre = FormSetError;
	fz_try(c) {
		pre = formValidateFieldValue(c, m_doc, nameUtf8, valueUtf8, opErr);
	}
	fz_catch(c) {
		pre = FormSetError;
		opErr = fz_caught_message(c) ? fz_caught_message(c) : "读取表单字段失败";
	}
	if (pre != FormSetOk) {
		const QString msg = opErr.empty() ? QStringLiteral("写入表单字段失败")
										  : QString::fromUtf8(opErr.c_str());
		return fail(formSetErrorCode(pre), msg, err);
	}

	if (!snapshotBeforeMutation(err)) return false;
	FormSetStatus st = FormSetError;
	opErr.clear();
	fz_try(c) {
		st = formSetFieldValue(c, m_doc, nameUtf8, valueUtf8, opErr);
	}
	fz_catch(c) {
		st = FormSetError;
		opErr = fz_caught_message(c) ? fz_caught_message(c) : "写入表单字段失败";
	}

	if (st == FormSetOk) {
		markOk();
		err.clear();
		markModified();
		return true;
	}

	rollbackFailedMutation();
	const QString msg = opErr.empty() ? QStringLiteral("写入表单字段失败")
									  : QString::fromUtf8(opErr.c_str());
	return fail(formSetErrorCode(st), msg, err);
}

FormHitStatus PdfEditSession::findFormFieldAt(int page, double x, double y,
											QString &name, QString &value, int &type, QString &err)
{
	name.clear();
	value.clear();
	type = 0;
	err.clear();
	if (!valid()) {
		fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
		return FormHitError;
	}
	FormFieldRecord rec;
	std::string opErr;
	const FormHitStatus st = formFindFieldAt(m_ctx.get(), m_doc, page, x, y, rec, opErr);
	if (st == FormHitError) {
		fail(PDF_EDIT_ERR_INTERNAL,
			 opErr.empty() ? QStringLiteral("查询表单字段失败") : QString::fromUtf8(opErr.c_str()), err);
		return st;
	}
	if (st == FormHitNone) {
		markOk();
		return st;
	}
	name = QString::fromUtf8(rec.name.c_str());
	value = QString::fromUtf8(rec.value.c_str());
	type = rec.type;
	markOk();
	return st;
}

bool PdfEditSession::formFieldOptions(const QString &fieldName, QVector<QString> &options, QString &err)
{
	options.clear();
	if (!requireOpen(err)) return false;
	if (fieldName.trimmed().isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("字段名不能为空"), err);
	std::vector<std::string> opts;
	std::string opErr;
	if (!scpdf::formFieldOptions(m_ctx.get(), m_doc, fieldName.toUtf8().toStdString(), opts, opErr)) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					opErr.empty() ? QStringLiteral("读取字段选项失败") : QString::fromUtf8(opErr.c_str()), err);
	}
	for (const std::string &s : opts) options.append(QString::fromUtf8(s.c_str()));
	err.clear();
	markOk();
	return true;
}

bool PdfEditSession::formFieldDisplayValue(const QString &fieldName, const QString &rawValue,
										   QString &display, QString &err)
{
	display = rawValue;
	if (!requireOpen(err)) return false;
	if (fieldName.trimmed().isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("字段名不能为空"), err);
	std::string out;
	std::string opErr;
	if (!scpdf::formFieldDisplayValue(m_ctx.get(), m_doc, fieldName.toUtf8().toStdString(),
									  rawValue.toUtf8().toStdString(), out, opErr)) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					opErr.empty() ? QStringLiteral("读取字段显示值失败") : QString::fromUtf8(opErr.c_str()), err);
	}
	display = QString::fromUtf8(out.c_str());
	err.clear();
	markOk();
	return true;
}

bool PdfEditSession::flattenForm(int flags, QString &err)
{
	if (!requireOpen(err)) return false;
	// 0/1 进度取消检查必须在拍快照前：取消不修改文档，也不得清 redo/结束事务
	if (progressCancelled(0, 1, "flatten-form")) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("已取消"), err);
	}
	if (!snapshotBeforeMutation(err)) return false;

	std::function<int(int, int, const char *)> prog = [this](int done, int total, const char *stage) -> int {
		return progressCancelled(done, total, stage) ? 1 : 0;
	};

	std::string opErr;
	FormFlattenStatus st = FormFlattenError;
	fz_context *c = m_ctx.get();
	fz_try(c) {
		st = formFlatten(c, m_doc, flags, prog, opErr);
	}
	fz_catch(c) {
		st = FormFlattenError;
		opErr = fz_caught_message(c) ? fz_caught_message(c) : "表单展平失败";
	}

	if (st == FormFlattenOk) {
		markOk();
		err.clear();
		markModified();
		return true;
	}

	rollbackFailedMutation();
	const QString msg = opErr.empty() ? QStringLiteral("表单展平失败")
									  : QString::fromUtf8(opErr.c_str());
	if (st == FormFlattenCancelled) return fail(PDF_EDIT_ERR_CANCELLED, msg, err);
	return fail(PDF_EDIT_ERR_INTERNAL, msg, err);
}

bool PdfEditSession::renderPage(int page, int widthPx, int heightPx, int flags,
								EditRenderBuffer &out, QString &err)
{
	out = EditRenderBuffer{};
	if (!requireOpen(err)) return false;
	// 与 PdfEditRenderOps 保持同一上限：单边 8192px、总像素 64M，参数越界统一返回 INVALID_ARG
	const long long pixels = static_cast<long long>(widthPx) * static_cast<long long>(heightPx);
	if (page < 0 || page >= m_pageCount || widthPx <= 0 || heightPx <= 0 ||
		widthPx > 8192 || heightPx > 8192 || pixels > 64LL * 1024 * 1024) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("渲染尺寸/页码非法（单边上限 8192px、总像素上限 64M）"), err);
	}

	EditRenderBuffer tmp;
	std::string opErr;
	bool ok = false;
	fz_context *c = m_ctx.get();
	fz_try(c) {
		ok = pdfEditRenderPageRGBA(c, m_doc, page, widthPx, heightPx, flags, tmp, opErr);
	}
	fz_catch(c) {
		ok = false;
		opErr = fz_caught_message(c) ? fz_caught_message(c) : "渲染页面失败";
	}
	if (!ok) {
		if (tmp.data) std::free(tmp.data);
		return fail(PDF_EDIT_ERR_INTERNAL, opErr.empty() ? QStringLiteral("渲染页面失败")
														: QString::fromUtf8(opErr.c_str()), err);
	}
	out = tmp;
	err.clear();
	markOk();
	return true;
}

bool PdfEditSession::bindPreview(PreviewReloadFn reload, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!reload) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("预览刷新回调为空"), err);
	m_previewReload = std::move(reload);
	if (m_previewDirty && m_autoPreviewRefresh) {
		schedulePreviewRefresh();
	} else if (!m_previewDirty) {
		clearPreviewDirty();
	}
	err.clear();
	markOk();
	return true;
}

void PdfEditSession::unbindPreview()
{
	stopPreviewTimer();
	// 若还有仅通过脏页渲染器更新、尚未写回预览引擎文档的修改，解绑前强制整篇重载一次，
	// 保证移除渲染器后预览仍停留在最新编辑结果（失败忽略，不覆盖最后一次业务错误）。
	bool flushDirty = m_previewReload && m_previewDirty;
	if (flushDirty && m_previewFlushCheck) flushDirty = m_previewFlushCheck();
	if (flushDirty) {
		const int keepCode = m_lastCode;
		const QString keepMsg = m_lastMsg;
		m_forceFullPreview = true;
		QString ignored;
		refreshPreview(ignored);
		m_forceFullPreview = false;
		m_lastCode = keepCode;
		m_lastMsg = keepMsg;
	}
	m_previewDirtyFn = nullptr;
	m_previewFlushCheck = nullptr;
	m_previewReload = nullptr;
	clearPreviewDirty();
	if (m_previewCleanup) {
		const auto cleanup = m_previewCleanup;
		m_previewCleanup = nullptr;
		cleanup();
	}
}

void PdfEditSession::detachPreviewBinding()
{
	// 预览已加载其它文档：只解除绑定并清理回调/脏状态，不回写旧预览、不触发刷新
	stopPreviewTimer();
	m_previewDirtyFn = nullptr;
	m_previewFlushCheck = nullptr;
	m_previewReload = nullptr;
	clearPreviewDirty();
	m_forceFullPreview = false;
	if (m_previewCleanup) {
		const auto cleanup = m_previewCleanup;
		m_previewCleanup = nullptr;
		cleanup();
	}
}

void PdfEditSession::setAutoPreviewRefresh(bool enabled)
{
	if (m_autoPreviewRefresh == enabled) return;
	m_autoPreviewRefresh = enabled;
	if (!enabled) {
		stopPreviewTimer();
		return;
	}
	// 关闭期间累积的脏页/结构变更在重新开启时立即补刷
	if (m_previewDirty && m_previewReload) schedulePreviewRefresh();
}

void PdfEditSession::setToolSink(std::function<void(int, const PdfEditAnnotStyle &)> sink)
{
	m_toolSink = std::move(sink);
}

bool PdfEditSession::setTool(int tool, const PdfEditAnnotStyle *annotStyle, QString &err)
{
	if (!requireOpen(err)) return false;
	if (tool < 0 || tool > 18) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("tool 取值非法: %1").arg(tool), err);
	m_tool = tool;
	m_toolStyle = PdfEditAnnotStyle{};
	m_toolStyle.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	m_toolStyle.h.version = PDF_EDIT_API_VERSION;
	const char *fontPath = nullptr;
	if (annotStyle) {
		fontPath = annotStyle->fontPath;
		m_toolStyle = *annotStyle;
		m_toolStyle.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
		m_toolStyle.h.version = PDF_EDIT_API_VERSION;
	}
	// TEXTBOX 字体请求可能是宿主临时字符串：复制到会话缓冲并让 m_toolStyle 指向它
	m_toolFontPath = fontPath ? QByteArray(fontPath) : QByteArray();
	m_toolStyle.fontPath = fontPath ? m_toolFontPath.constData() : nullptr;
	if (m_toolSink) {
		const auto sink = m_toolSink;
		sink(m_tool, m_toolStyle);
	}
	err.clear();
	markOk();
	return true;
}

void PdfEditSession::setChangedCallback(PdfEditChangedCallback cb, void *userData)
{
	m_changedCb = cb;
	m_changedUser = userData;
}

void PdfEditSession::notifyChanged(int reason)
{
	if (!m_changedCb || m_inNotify) return;
	m_inNotify = true;
	const PdfEditChangedCallback cb = m_changedCb;
	void *const ud = m_changedUser;
	PdfEditHandle pub = reinterpret_cast<PdfEditHandle>(m_publicHandle ? m_publicHandle : static_cast<void *>(this));
	m_callbackDepth++;
	if (cb) cb(pub, reason, ud);
	m_callbackDepth--;
	m_inNotify = false;
}

void PdfEditSession::setProgressCallback(PdfEditProgressCallback cb, void *userData)
{
	m_progressCb = cb;
	m_progressUser = userData;
}

bool PdfEditSession::progressCancelled(int done, int total, const char *stage)
{
	if (!m_progressCb) return false;
	m_callbackDepth++;
	const bool cancelled = m_progressCb(done, total, stage ? stage : "", m_progressUser) != 0;
	m_callbackDepth--;
	return cancelled;
}

void PdfEditSession::clearPreviewDirty()
{
	m_previewDirty = false;
	m_structureDirty = false;
	m_allPagesDirty = false;
	m_dirtyPages.clear();
}

void PdfEditSession::invalidatePreviewAll(bool structure)
{
	m_allPagesDirty = true;
	m_dirtyPages.clear();
	if (structure) m_structureDirty = true;
	m_previewDirty = true;
}

void PdfEditSession::markModifiedInternal(int dirtyPage, bool structure)
{
	m_modified = true;
	if (structure) {
		m_structureDirty = true;
		m_allPagesDirty = true;
		m_dirtyPages.clear();
	} else if (dirtyPage >= 0) {
		m_dirtyPages.insert(dirtyPage);
	} else if (dirtyPage == -1) {
		m_allPagesDirty = true;
	}
	if (dirtyPage != -2) m_previewDirty = true;
	if (m_inBatch) {
		m_batchChanged = true;
		return;
	}
	notifyChanged(0);
	if (dirtyPage != -2) schedulePreviewRefresh();
}

void PdfEditSession::markModified()
{
	markModifiedInternal(-1, false);
}

void PdfEditSession::markModifiedPage(int page)
{
	markModifiedInternal(page, false);
}

void PdfEditSession::markStructureModified()
{
	markModifiedInternal(-1, true);
}

void PdfEditSession::markSelectionChanged()
{
	notifyChanged(2);
}

QVector<int> PdfEditSession::dirtyPageList() const
{
	QVector<int> pages;
	if (m_allPagesDirty) {
		pages.reserve(m_pageCount);
		for (int i = 0; i < m_pageCount; ++i) pages.append(i);
		return pages;
	}
	pages.reserve(m_dirtyPages.size());
	for (int p : m_dirtyPages) {
		if (p >= 0 && p < m_pageCount) pages.append(p);
	}
	std::sort(pages.begin(), pages.end());
	return pages;
}

void PdfEditSession::schedulePreviewRefresh()
{
	if (!m_previewReload || !m_autoPreviewRefresh) return;
	if (m_inBatch) {
		m_previewDirty = true;
		return;
	}
	if (!m_previewDirty) return;
	if (!m_previewTimer) {
		m_previewTimer = new QTimer();
		m_previewTimer->setSingleShot(true);
		QObject::connect(m_previewTimer, &QTimer::timeout, m_previewTimer, [this]() {
			if (!m_previewReload || !m_autoPreviewRefresh || !m_previewDirty) return;
			QString ignored;
			refreshPreview(ignored);
		});
	}
	m_previewTimer->start(100);
}

void PdfEditSession::stopPreviewTimer()
{
	if (m_previewTimer) {
		m_previewTimer->stop();
		delete m_previewTimer;
		m_previewTimer = nullptr;
	}
}

bool PdfEditSession::refreshPreview(QString &err)
{
	if (!requireOpen(err)) return false;
	if (!m_previewReload) return fail(PDF_EDIT_ERR_STATE, QStringLiteral("未绑定预览"), err);
	stopPreviewTimer();

	// M6 复审：普通内容级修改优先交给预览侧脏页局部刷新（渲染器直读工作副本，不清空其它页缓存、
	// 不整篇序列化/重载）；页树/尺寸/结构变化、强制刷新或预览未加载文档时再走整篇明文重载。
	if (!m_forceFullPreview && !m_structureDirty && m_previewDirtyFn) {
		const QVector<int> pages = dirtyPageList();
		if (!pages.isEmpty() && m_previewDirtyFn(pages)) {
			m_dirtyPages.clear();
			m_allPagesDirty = false;
			m_previewDirty = false;
			err.clear();
			markOk();
			return true;
		}
	}

	// 预览刷新绝不走子集化（避免每次编辑都临时裁剪字体）；与 Save 一致去加密输出明文 buffer
	// （保留原加密的 PDF 若直接导出加密字节，预览无密码打开会失败）
	PdfEditSaveOptions o = pdfEditDefaultSaveOptions();
	o.mode = 1;
	o.garbage = 0;
	o.makeBackup = 0;
	o.compress = 1;
	o.encryptMode = 1;

	QByteArray data;
	if (!serializeCurrent(o, data, err, /*subsetFonts=*/false)) return false;
	QString hookErr;
	if (!m_previewReload) return fail(PDF_EDIT_ERR_STATE, QStringLiteral("未绑定预览"), err);
	if (!m_previewReload(data, hookErr)) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					hookErr.isEmpty() ? QStringLiteral("预览重载失败") : hookErr, err);
	}
	clearPreviewDirty();
	m_forceFullPreview = false;
	err.clear();
	markOk();
	return true;
}

} // namespace scpdf
