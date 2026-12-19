#include "reader.hpp"
#include "storage/store.hpp"
#include <fpdf_text.h>
#include <fpdf_annot.h>
#include <fpdf_save.h>
#include <fpdfview.h>
#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QElapsedTimer>
#include <QThread>
#include <mutex>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLibrary>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
std::mutex& pdfiumLock() {
    static std::mutex lock;
    return lock;
}
template <class Fn> struct PdfCall {
    Fn fn;
    template <class... A> auto operator()(A&&... args) const {
        std::lock_guard guard(pdfiumLock());
        return fn(std::forward<A>(args)...);
    }
};
// Resolve PDFium only when opening the first PDF.
struct PdfApi {
    QLibrary library{QCoreApplication::applicationDirPath() + "/pdfium.dll"};
    template <typename T> T load(const char* symbol) {
        auto function = library.resolve(symbol);
        if (!function)
            throw std::runtime_error("无法加载 PDF 阅读组件 pdfium.dll，请从完整发布包启动。");
        return reinterpret_cast<T>(function);
    }
#define PDF_API(name)                                                                                   \
    PdfCall<decltype(&::name)> name {                                                                   \
        load<decltype(&::name)>(#name)                                                                  \
    }
    PDF_API(FPDF_InitLibrary);
    PDF_API(FPDF_DestroyLibrary);
    PDF_API(FPDF_LoadMemDocument64);
    PDF_API(FPDF_CloseDocument);
    PDF_API(FPDF_GetPageCount);
    PDF_API(FPDF_LoadPage);
    PDF_API(FPDF_ClosePage);
    PDF_API(FPDF_GetPageWidthF);
    PDF_API(FPDF_GetPageHeightF);
    PDF_API(FPDF_DeviceToPage);
    PDF_API(FPDF_PageToDevice);
    PDF_API(FPDFPage_GetAnnotCount);
    PDF_API(FPDFPage_GetAnnot);
    PDF_API(FPDFPage_CloseAnnot);
    PDF_API(FPDFAnnot_GetSubtype);
    PDF_API(FPDFAnnot_GetStringValue);
    PDF_API(FPDFAnnot_SetStringValue);
    PDF_API(FPDFAnnot_GetAttachmentPoints);
    PDF_API(FPDFAnnot_CountAttachmentPoints);
    PDF_API(FPDFPage_RemoveAnnot);
    PDF_API(FPDFPage_CreateAnnot);
    PDF_API(FPDFAnnot_SetColor);
    PDF_API(FPDFAnnot_SetRect);
    PDF_API(FPDFAnnot_AppendAttachmentPoints);
    PDF_API(FPDF_SaveAsCopy);
    PDF_API(FPDFText_GetBoundedText);
    PDF_API(FPDFBitmap_CreateEx);
    PDF_API(FPDFBitmap_Destroy);
    PDF_API(FPDF_RenderPageBitmap);
    PDF_API(FPDFText_LoadPage);
    PDF_API(FPDFText_ClosePage);
    PDF_API(FPDFText_CountChars);
    PDF_API(FPDFText_GetUnicode);
    PDF_API(FPDFText_GetCharIndexAtPos);
    PDF_API(FPDFText_CountRects);
    PDF_API(FPDFText_GetRect);
#undef PDF_API
    PdfApi() {
        FPDF_InitLibrary();
    }
    ~PdfApi() {
        FPDF_DestroyLibrary();
    }
};
PdfApi& api() {
    static PdfApi instance;
    return instance;
}
struct CloseHandleDeleter {
    void operator()(void* handle) const {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
};
struct Unmap {
    void operator()(void* view) const {
        UnmapViewOfFile(view);
    }
};
struct Document {
    QString path, digest;
    std::unique_ptr<void, CloseHandleDeleter> file, mapping;
    std::unique_ptr<void, Unmap> bytes;
    FPDF_DOCUMENT pdf{};
    explicit Document(const QString& name, bool hash = true) : path(QFileInfo(name).absoluteFilePath()) {
        file.reset(CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
        LARGE_INTEGER size{};
        if (file.get() == INVALID_HANDLE_VALUE || !GetFileSizeEx(file.get(), &size) ||
            size.QuadPart <= 0)
            throw std::runtime_error("无法读取 PDF 文件。");
        mapping.reset(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
        bytes.reset(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
        if (!bytes)
            throw std::runtime_error("无法读取 PDF 内容。");
        const auto content = QByteArrayView(static_cast<const char*>(bytes.get()), size.QuadPart);
        if (hash)
            digest = QString::fromLatin1(
                QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex());
        pdf = api().FPDF_LoadMemDocument64(bytes.get(), content.size(), nullptr);
        if (!pdf)
            throw std::runtime_error("无法打开 PDF。加密文件请先导出可阅读的副本。");
    }
    ~Document() {
        api().FPDF_CloseDocument(pdf);
    }
};
struct Range {
    int page, first, last; // PDFium character indexes, last exclusive.
};
struct Region {
    int page;
    QRect box; // Millionths of the displayed page, origin at the upper left.
    static constexpr int units = 1000000;
    QString description() const {
        auto percent = [](int value) {
            return QString::number(double(value) * 100 / units, 'f', 2) + "%";
        };
        return QString("图像区域 · 左上 (%1, %2) 至右下 (%3, %4)")
            .arg(percent(box.left()), percent(box.top()), percent(box.right()), percent(box.bottom()));
    }
};
struct Page {
    FPDF_PAGE handle;
    FPDF_TEXTPAGE text;
    int index, count;
    Page(FPDF_DOCUMENT doc, int n)
        : handle(api().FPDF_LoadPage(doc, n)), text(nullptr), index(n), count(0) {
        if (!handle)
            throw std::runtime_error("无法渲染这一页。");
        text = api().FPDFText_LoadPage(handle);
        if (text)
            count = api().FPDFText_CountChars(text);
    }
    ~Page() {
        if (text)
            api().FPDFText_ClosePage(text);
        api().FPDF_ClosePage(handle);
    }
    QString quote(Range range) const {
        if (range.page != index || range.first < 0 || range.last <= range.first || range.last > count)
            return {};
        QString result;
        for (int i = range.first; i < range.last; ++i) {
            char32_t code = api().FPDFText_GetUnicode(text, i);
            if (code > 0 && code <= 0x10ffff)
                result.append(QChar::fromUcs4(code));
        }
        return result;
    }
};

using Quads = QMap<int, QList<FS_QUADPOINTSF>>;
Quads annotationQuads(const voice::Selection& note, const QString& digest, FPDF_DOCUMENT doc);
class PageCanvas final : public QWidget {
  public:
    Document doc;
    std::unique_ptr<Page> page;
    std::optional<Range> chosen;
    bool regionMode = false;
    std::optional<QPoint> corner;
    std::optional<Region> chosenRegion;
    std::function<void()> changed;
    QList<voice::Selection> anchors;
    QList<QRect> marks;
    QImage raster;
    double zoom = 1.5;
    int pressed = -1;
    std::optional<voice::Selection> sumatraSelection;

    explicit PageCanvas(const QString& path, QWidget* parent) : QWidget(parent), doc(path) {
        setObjectName("pdfPageCanvas");
        setAccessibleName("PDF 页面");
        setCursor(Qt::IBeamCursor);
        openPage(0);
    }
    void openPage(int index) {
        page = std::make_unique<Page>(doc.pdf, index);
        clearSelection();
        render();
    }
    void clearSelection() {
        sumatraSelection.reset();
        chosen.reset();
        chosenRegion.reset();
        corner.reset();
        pressed = -1;
        update();
    }
    void render() {
        const auto w = api().FPDF_GetPageWidthF(page->handle);
        const auto h = api().FPDF_GetPageHeightF(page->handle);
        if (!std::isfinite(w) || !std::isfinite(h) || w <= 0 || h <= 0)
            throw std::runtime_error("PDF 页面的尺寸无效。");
        // Limit a single displayed page to 12 MP even on very large engineering drawings.
        const auto scale =
            std::min({zoom, 8192.0 / std::max(w, h), std::sqrt(12000000.0 / (double(w) * h))});
        const QSize size(std::max(1, qRound(w * scale)), std::max(1, qRound(h * scale)));
        raster = QImage(size, QImage::Format_RGB32);
        if (raster.isNull())
            throw std::runtime_error("可用内存不足以显示这一页。");
        raster.fill(Qt::white);
        auto bitmap = api().FPDFBitmap_CreateEx(size.width(), size.height(), FPDFBitmap_BGRx,
                                                raster.bits(), raster.bytesPerLine());
        if (!bitmap)
            throw std::runtime_error("无法建立 PDF 页面位图。");
        api().FPDF_RenderPageBitmap(bitmap, page->handle, 0, 0, size.width(), size.height(), 0,
                                    FPDF_ANNOT);
        api().FPDFBitmap_Destroy(bitmap);
        setFixedSize(size);
        rebuildMarks();
    }
    QStringList tokenFields(const voice::Selection& anchor) const {
        if (QFileInfo(QString::fromStdWString(anchor.path))
                .absoluteFilePath()
                .compare(doc.path, Qt::CaseInsensitive))
            return {};
        auto fields = QString::fromStdWString(anchor.token).split('/');
        if (fields.size() < 3 || fields[1] != doc.digest)
            return {};
        return fields;
    }
    std::optional<Range> rangeFor(const voice::Selection& anchor) const {
        auto fields = tokenFields(anchor);
        if (fields.size() != 5 || fields[0] != "pdf1")
            return {};
        bool p, a, b;
        Range range{fields[2].toInt(&p), fields[3].toInt(&a), fields[4].toInt(&b)};
        if (!p || !a || !b || range.page < 0 || range.page >= api().FPDF_GetPageCount(doc.pdf) ||
            range.first < 0 || range.last <= range.first || anchor.quote.empty())
            return {};
        return range;
    }
    std::optional<Region> regionFor(const voice::Selection& anchor) const {
        const auto fields = tokenFields(anchor);
        if (fields.size() != 4 || fields[0] != "pdf1r")
            return {};
        bool pageOk;
        int n = fields[2].toInt(&pageOk);
        auto coords = fields[3].split(',');
        if (!pageOk || n < 0 || n >= api().FPDF_GetPageCount(doc.pdf) || coords.size() != 4)
            return {};
        int values[4];
        for (int i = 0; i < 4; i++) {
            bool ok;
            values[i] = coords[i].toInt(&ok);
            if (!ok || values[i] < 0 || values[i] > Region::units)
                return {};
        }
        if (values[0] >= values[2] || values[1] >= values[3])
            return {};
        Region region{n, QRect(QPoint(values[0], values[1]), QPoint(values[2], values[3]))};
        return region.description().toStdWString() == anchor.quote ? std::optional(region)
                                                                   : std::nullopt;
    }
    QRect pixels(const Region& region) const {
        auto point = [this](QPoint p) {
            return QPoint(qRound(double(p.x()) * width() / Region::units),
                          qRound(double(p.y()) * height() / Region::units));
        };
        return {point(region.box.topLeft()), point(region.box.bottomRight())};
    }
    QPoint normalized(QPoint pixel) const {
        return {qRound(double(std::clamp(pixel.x(), 0, width())) * Region::units / width()),
                qRound(double(std::clamp(pixel.y(), 0, height())) * Region::units / height())};
    }
    QPoint point(double x, double y) const {
        int dx = 0, dy = 0;
        api().FPDF_PageToDevice(page->handle, 0, 0, width(), height(), 0, x, y, &dx, &dy);
        return {dx, dy};
    }
    QList<QRect> rectangles(Range range) const {
        QList<QRect> result;
        int count = api().FPDFText_CountRects(page->text, range.first, range.last - range.first);
        for (int i = 0; i < count; ++i) {
            double left, top, right, bottom;
            if (api().FPDFText_GetRect(page->text, i, &left, &top, &right, &bottom))
                result.append(QRect(point(left, top), point(right, bottom)).normalized());
        }
        return result;
    }
    void rebuildMarks() {
        marks.clear();
        for (const auto& anchor : anchors) {
            if (anchor.token.starts_with(L"sum1/")) {
                if (tokenFields(anchor).isEmpty())
                    continue;
                auto native = annotationQuads(anchor, doc.digest, doc.pdf);
                for (auto q : native.value(page->index))
                    marks.append(nativeBox(q));
                continue;
            }
            if (anchor.token.starts_with(L"pdf1r/")) {
                auto region = regionFor(anchor);
                if (region && region->page == page->index)
                    marks.append(pixels(*region));
                continue;
            }
            auto range = rangeFor(anchor);
            if (range && range->page == page->index &&
                page->quote(*range).toStdWString() == anchor.quote)
                marks.append(rectangles(*range));
        }
        update();
    }
    std::optional<voice::Selection> selection() const {
        if (sumatraSelection)
            return sumatraSelection;
        if (chosenRegion) {
            const auto& region = *chosenRegion;
            const auto box = region.box;
            QString token = QString("pdf1r/%1/%2/%3,%4,%5,%6")
                                .arg(doc.digest)
                                .arg(region.page)
                                .arg(box.left())
                                .arg(box.top())
                                .arg(box.right())
                                .arg(box.bottom());
            return voice::Selection{doc.path.toStdWString(), L"PDF",
                                    QString("第 %1 页 · 区域").arg(region.page + 1).toStdWString(),
                                    region.description().toStdWString(), token.toStdWString()};
        }
        if (!chosen)
            return {};
        const auto range = *chosen;
        const auto text = page->quote(range);
        if (text.trimmed().isEmpty())
            return {};
        const QString location =
            QString("第 %1 页 · 字符 %2–%3").arg(range.page + 1).arg(range.first + 1).arg(range.last);
        const QString token =
            QString("pdf1/%1/%2/%3/%4").arg(doc.digest).arg(range.page).arg(range.first).arg(range.last);
        return voice::Selection{doc.path.toStdWString(), L"PDF", location.toStdWString(),
                                text.toStdWString(), token.toStdWString()};
    }
    QRect nativeBox(const FS_QUADPOINTSF& q) const {
        QPolygon polygon;
        polygon << point(q.x1, q.y1) << point(q.x2, q.y2) << point(q.x3, q.y3) << point(q.x4, q.y4);
        return polygon.boundingRect();
    }
    int hit(QPoint pos, bool dragging = false) const {
        if (!page->text || (!dragging && !rect().contains(pos)))
            return -1;
        if (dragging) {
            pos.setX(std::clamp(pos.x(), 0, width() - 1));
            pos.setY(std::clamp(pos.y(), 0, height() - 1));
        }
        double x, y;
        if (!api().FPDF_DeviceToPage(page->handle, 0, 0, width(), height(), 0, pos.x(), pos.y(), &x, &y))
            return -1;
        int glyph = api().FPDFText_GetCharIndexAtPos(page->text, x, y, 3, 3);
        if (glyph < 0 && dragging) {
            // PDFium centers its hit box on x. Reach both page edges when the drag ends in a margin.
            const auto spread = 2.0 * std::max(api().FPDF_GetPageWidthF(page->handle),
                                               api().FPDF_GetPageHeightF(page->handle));
            glyph = api().FPDFText_GetCharIndexAtPos(page->text, x, y, spread, 3);
        }
        return glyph;
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton)
            return;
        clearSelection();
        if (regionMode)
            corner = e->position().toPoint();
        else
            pressed = hit(e->position().toPoint());
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (corner) {
            const QPoint end = e->position().toPoint();
            const QRect box = QRect(normalized(*corner), normalized(end)).normalized();
            if (std::abs(end.x() - corner->x()) >= 3 && std::abs(end.y() - corner->y()) >= 3 &&
                box.left() < box.right() && box.top() < box.bottom())
                chosenRegion = Region{page->index, box};
            else
                chosenRegion.reset();
            update();
            return;
        }
        if (pressed < 0)
            return;
        int end = hit(e->position().toPoint(), true);
        if (end >= 0) {
            chosen = Range{page->index, std::min(pressed, end), std::max(pressed, end) + 1};
            update();
        }
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton)
            return;
        mouseMoveEvent(e);
        pressed = -1;
        corner.reset();
        if (changed)
            changed();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.drawImage(0, 0, raster);
        for (const auto& rect : marks)
            painter.fillRect(rect, QColor(255, 198, 57, 108));
        if (chosen)
            for (const auto& rect : rectangles(*chosen))
                painter.fillRect(rect, QColor(64, 134, 232, 96));
        if (chosenRegion) {
            const auto box = pixels(*chosenRegion);
            painter.fillRect(box, QColor(64, 134, 232, 62));
            painter.setPen(QPen(QColor("#3478bb"), 1, Qt::DashLine));
            painter.drawRect(box);
        }
    }
};
class PageScroll final : public QScrollArea {
  public:
    explicit PageScroll(QSpinBox* number, QWidget* parent) : QScrollArea(parent), number_(number) {
        connect(number, &QSpinBox::valueChanged, this, [this] { edgeDistance_ = 0; });
    }

  protected:
    void wheelEvent(QWheelEvent* event) override {
        const bool pixels = !event->pixelDelta().isNull();
        const auto delta = pixels ? event->pixelDelta() : event->angleDelta();
        if (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd ||
            pixels != pixelUnits_)
            edgeDistance_ = 0;
        pixelUnits_ = pixels;
        if (event->modifiers() != Qt::NoModifier) {
            edgeDistance_ = 0;
            QScrollArea::wheelEvent(event);
            return;
        }
        auto* bar = verticalScrollBar();
        auto* horizontal = horizontalScrollBar();
        if (pixels)
            horizontal->setValue(horizontal->value() - delta.x());
        const auto canTurn = [&](int distance) {
            if (distance < 0)
                return bar->value() == bar->maximum() && number_->value() < number_->maximum();
            return distance > 0 && bar->value() == bar->minimum() && number_->value() > 1;
        };
        if (!canTurn(delta.y()) || std::abs(delta.x()) > std::abs(delta.y())) {
            edgeDistance_ = 0;
            if (pixels) {
                bar->setValue(bar->value() - delta.y());
                event->accept();
            } else {
                QScrollArea::wheelEvent(event);
            }
            return;
        }
        event->accept();
        if ((edgeDistance_ > 0) != (delta.y() > 0))
            edgeDistance_ = 0;
        int remaining = edgeDistance_ + delta.y();
        edgeDistance_ = 0;
        // A full wheel notch or a deliberate touchpad movement crosses the page edge.
        const int threshold = pixels ? std::max(1, 4 * QApplication::startDragDistance()) : 120;
        while (canTurn(remaining)) {
            if (std::abs(remaining) < threshold) {
                edgeDistance_ = remaining;
                return;
            }
            const int x = horizontal->value();
            const int oldPage = number_->value();
            const bool next = remaining < 0;
            number_->setValue(oldPage + (next ? 1 : -1));
            if (oldPage == number_->value())
                return;
            bar->setValue(next ? bar->minimum() : bar->maximum());
            horizontal->setValue(x);
            remaining += next ? threshold : -threshold;
        }
        if (pixels) {
            bar->setValue(bar->value() - remaining);
        } else if (remaining) {
            QWheelEvent rest(event->position(), event->globalPosition(), {}, {0, remaining},
                             event->buttons(), event->modifiers(), event->phase(), event->inverted(),
                             event->source(), event->pointingDevice());
            QScrollArea::wheelEvent(&rest);
        }
    }

  private:
    QSpinBox* number_;
    int edgeDistance_ = 0;
    bool pixelUnits_ = false;
};
} // namespace

struct PdfReader::Data {
    PageCanvas* canvas;
    QSpinBox* number;
    QScrollArea* scroll;
    QLabel* status;
    QPushButton* region;
};
PdfReader::PdfReader(const QString& path) : data_(std::make_unique<Data>()) {
    setAttribute(Qt::WA_QuitOnClose, false);
    setWindowTitle(QFileInfo(path).fileName() + " · PDF 阅读");
    resize(900, 780);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 4, 0, 0);
    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(10, 4, 10, 4);
    layout->addLayout(bar);
    auto* canvas = new PageCanvas(path, this);
    data_->canvas = canvas;
    auto* prev = new QPushButton("上一页", this);
    auto* next = new QPushButton("下一页", this);
    auto* number = new QSpinBox(this);
    data_->number = number;
    number->setObjectName("pdfPageNumber");
    number->setAccessibleName("页码");
    number->setKeyboardTracking(false);
    number->setRange(1, api().FPDF_GetPageCount(canvas->doc.pdf));
    bar->addWidget(prev);
    bar->addWidget(number);
    bar->addWidget(new QLabel(QString("/ %1 页").arg(number->maximum()), this));
    bar->addWidget(next);
    bar->addStretch();
    auto* region = new QPushButton("框选区域", this);
    region->setObjectName("pdfRegionMode");
    region->setToolTip("在图表或扫描页上拖出要批注的矩形");
    region->setCheckable(true);
    data_->region = region;
    bar->addWidget(region);
    auto* smaller = new QPushButton("缩小", this);
    auto* larger = new QPushButton("放大", this);
    bar->addWidget(smaller);
    bar->addWidget(larger);
    auto* scroll = new PageScroll(number, this);
    data_->scroll = scroll;
    scroll->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    scroll->setWidget(canvas);
    layout->addWidget(scroll);
    auto* status = new QLabel(this);
    status->setContentsMargins(12, 2, 12, 6);
    data_->status = status;
    layout->addWidget(status);
    auto describe = [=] {
        prev->setEnabled(number->value() > 1);
        next->setEnabled(number->value() < number->maximum());
        status->setText(canvas->regionMode
                            ? "在页面上拖出一个矩形即可批注，再点“框选区域”回到文字选择"
                            : (canvas->page->count ? "拖动选择原文即可录制选区批注"
                                                   : "本页没有文本层，点“框选区域”即可批注图像"));
    };
    describe();
    connect(region, &QPushButton::toggled, this, [=, this](bool checked) {
        canvas->regionMode = checked;
        canvas->setCursor(checked ? Qt::CrossCursor : Qt::IBeamCursor);
        canvas->clearSelection();
        describe();
        if (onSelectionChanged)
            onSelectionChanged();
    });
    canvas->changed = [this] {
        if (onSelectionChanged)
            onSelectionChanged();
    };
    connect(number, &QSpinBox::valueChanged, this, [=, this](int n) {
        try {
            canvas->openPage(n - 1);
            scroll->ensureVisible(0, 0);
            describe();
            if (onSelectionChanged)
                onSelectionChanged();
        } catch (const std::exception& error) {
            QSignalBlocker block(number);
            number->setValue(canvas->page->index + 1);
            status->setText(QString::fromUtf8(error.what()));
        }
    });
    connect(prev, &QPushButton::clicked, number, &QSpinBox::stepDown);
    connect(next, &QPushButton::clicked, number, &QSpinBox::stepUp);
    auto zoom = [=](double factor) {
        const auto previousSize = canvas->size();
        const auto center = canvas->mapFrom(scroll->viewport(), scroll->viewport()->rect().center());
        canvas->zoom = std::clamp(canvas->zoom * factor, .5, 4.);
        try {
            canvas->render();
            const QPoint target(qRound(double(center.x()) * canvas->width() / previousSize.width()),
                                qRound(double(center.y()) * canvas->height() / previousSize.height()));
            const auto actual = canvas->mapFrom(scroll->viewport(), scroll->viewport()->rect().center());
            scroll->horizontalScrollBar()->setValue(scroll->horizontalScrollBar()->value() + target.x() -
                                                    actual.x());
            scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->value() + target.y() -
                                                  actual.y());
        } catch (const std::exception& error) {
            status->setText(QString::fromUtf8(error.what()));
        }
    };
    connect(smaller, &QPushButton::clicked, this, [=] { zoom(.8); });
    connect(larger, &QPushButton::clicked, this, [=] { zoom(1.25); });
    new QShortcut(QKeySequence(Qt::Key_PageDown), this, [=] { number->stepUp(); });
    new QShortcut(QKeySequence(Qt::Key_PageUp), this, [=] { number->stepDown(); });
    new QShortcut(QKeySequence::Copy, this, [=] {
        auto selection = canvas->selection();
        if (selection)
            QApplication::clipboard()->setText(QString::fromStdWString(selection->quote));
    });
}
PdfReader::~PdfReader() = default;
std::optional<voice::Selection> PdfReader::selection() const {
    return data_->canvas->selection();
}
void PdfReader::setHighlights(const QList<voice::Selection>& anchors) {
    data_->canvas->anchors = anchors;
    data_->canvas->rebuildMarks();
}
bool PdfReader::reveal(const voice::Selection& anchor) {
    auto canvas = data_->canvas;
    if (anchor.token.starts_with(L"sum1/")) {
        if (canvas->tokenFields(anchor).isEmpty())
            return false;
        const auto quads = annotationQuads(anchor, canvas->doc.digest, canvas->doc.pdf);
        if (quads.isEmpty())
            return false;
        const auto n = quads.firstKey();
        data_->number->setValue(n + 1);
        if (canvas->page->index != n)
            return false;
        canvas->clearSelection();
        canvas->sumatraSelection = anchor;
        const auto center = canvas->nativeBox(quads.first().first()).center();
        data_->scroll->ensureVisible(center.x(), center.y(), 32, 32);
        canvas->update();
        if (onSelectionChanged)
            onSelectionChanged();
        return true;
    }
    if (anchor.token.starts_with(L"pdf1r/")) {
        auto region = canvas->regionFor(anchor);
        if (!region)
            return false;
        data_->number->setValue(region->page + 1);
        if (canvas->page->index != region->page)
            return false;
        data_->region->setChecked(true);
        canvas->chosenRegion = region;
        canvas->update();
        const auto center = canvas->pixels(*region).center();
        data_->scroll->ensureVisible(center.x(), center.y(), 32, 32);
        if (onSelectionChanged)
            onSelectionChanged();
        return true;
    }
    auto range = canvas->rangeFor(anchor);
    if (!range)
        return false;
    try {
        if (range->page != canvas->page->index) {
            Page target(canvas->doc.pdf, range->page);
            if (target.quote(*range).toStdWString() != anchor.quote)
                return false;
            data_->number->setValue(range->page + 1);
        }
        if (canvas->page->quote(*range).toStdWString() != anchor.quote)
            return false;
        data_->region->setChecked(false);
        canvas->chosen = range;
        canvas->update();
        const auto bounds = canvas->rectangles(*range);
        if (!bounds.isEmpty())
            data_->scroll->ensureVisible(bounds.front().center().x(), bounds.front().center().y(), 32,
                                         32);
        if (onSelectionChanged)
            onSelectionChanged();
        return true;
    } catch (const std::exception&) {
        return false;
    }
}
bool PdfReader::event(QEvent* event) {
    if (event->type() == QEvent::DeferredDelete)
        return QWidget::event(event);
    bool result = QWidget::event(event);
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::WindowActivate:
    case QEvent::WindowStateChange:
    case QEvent::Hide:
    case QEvent::Show:
        if (onWindowChanged)
            onWindowChanged();
        break;
    default:
        break;
    }
    return result;
}

#include "sumatra.inc"
