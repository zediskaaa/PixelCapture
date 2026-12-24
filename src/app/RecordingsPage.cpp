#include "RecordingsPage.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QShortcut>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

using theme::Glyph;

namespace {

enum Role { PathRole = Qt::UserRole + 1, MetaRole, DateRole, DurationRole };

class RecordingDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return {400, 92}; }
    void paint(QPainter* p, const QStyleOptionViewItem& o, const QModelIndex& i) const override {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setRenderHint(QPainter::SmoothPixmapTransform);
        const QRect card = o.rect.adjusted(0, 3, -6, -3);
        const bool selected = o.state & QStyle::State_Selected, hover = o.state & QStyle::State_MouseOver;
        if (selected || hover) {
            p->setPen(selected ? QPen(QColor(0x5B, 0x4C, 0x94), 1) : Qt::NoPen);
            p->setBrush(selected ? QColor(0x25, 0x21, 0x36) : QColor(0x18, 0x17, 0x1E));
            p->drawRoundedRect(QRectF(card).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
        }
        const QRect frame(card.left() + 8, card.top() + 7, 128, 72);
        QPainterPath clip;
        clip.addRoundedRect(frame, 5, 5);
        p->setClipPath(clip);
        p->fillRect(frame, QColor(0x0B, 0x0A, 0x0F));
        const auto image = i.data(Qt::DecorationRole).value<QImage>();
        if (!image.isNull()) {
            const QSize s = image.size().scaled(frame.size(), Qt::KeepAspectRatio);
            p->drawImage(QRect(frame.center().x() - s.width() / 2 + 1, frame.center().y() - s.height() / 2 + 1, s.width(), s.height()), image);
        } else {
            theme::drawGlyph(*p, frame, Glyph::Recorder, QColor(0x57, 0x52, 0x68), 22);
        }
        p->setClipping(false);
        const QString duration = i.data(DurationRole).toString();
        QFont tiny = o.font;
        tiny.setPixelSize(11);
        p->setFont(tiny);
        const int w = p->fontMetrics().horizontalAdvance(duration) + 10;
        const QRect badge(frame.right() - w - 3, frame.bottom() - 19, w, 16);
        p->setPen(Qt::NoPen);
        p->setBrush(QColor(8, 6, 14, 200));
        p->drawRoundedRect(badge, 3, 3);
        p->setPen(theme::kText);
        p->drawText(badge, Qt::AlignCenter, duration);

        const QRect text(frame.right() + 16, card.top() + 12, card.right() - frame.right() - 28, 62);
        QFont title = o.font;
        title.setPixelSize(14);
        title.setWeight(QFont::DemiBold);
        p->setFont(title);
        p->drawText(QRect(text.left(), text.top(), text.width(), 20), Qt::AlignVCenter, p->fontMetrics().elidedText(i.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, text.width()));
        p->setFont(o.font);
        p->setPen(theme::kMuted);
        p->drawText(QRect(text.left(), text.top() + 23, text.width(), 18), Qt::AlignVCenter, p->fontMetrics().elidedText(i.data(MetaRole).toString(), Qt::ElideRight, text.width()));
        p->drawText(QRect(text.left(), text.top() + 42, text.width(), 18), Qt::AlignVCenter, i.data(DateRole).toString());
        p->restore();
    }
};

}  // namespace

RecordingsPage::RecordingsPage(Controller& controller, HistoryStore& store, QWidget* parent) : QWidget(parent), controller_(controller), store_(store) {
    setObjectName(QStringLiteral("page"));
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 18, 18, 16);
    root->setSpacing(12);
    auto* top = new QHBoxLayout;
    top->addWidget(makeLabel(tr("Recordings"), "heading", this));
    total_ = makeLabel({}, "muted", this);
    top->addSpacing(8);
    top->addWidget(total_, 1, Qt::AlignBottom);
    auto* folder = new QPushButton(theme::icon(Glyph::Folder), QLatin1Char(' ') + tr("Open folder"), this);
    top->addWidget(folder);
    root->addLayout(top);
    banner_ = new Banner(this);
    root->addWidget(banner_);

    model_ = new QStandardItemModel(this);
    list_ = new QListView(this);
    list_->setModel(model_);
    list_->setItemDelegate(new RecordingDelegate(list_));
    list_->setMouseTracking(true);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    list_->setAccessibleName(tr("Recordings"));
    root->addWidget(list_, 1);
    empty_ = makeLabel(tr("Nothing recorded yet. Finished recordings from the output folder appear here."), "muted", this);
    empty_->setAlignment(Qt::AlignCenter);
    root->addWidget(empty_, 1);

    actions_ = new QWidget(this);
    auto* row = new QHBoxLayout(actions_);
    row->setContentsMargins(0, 0, 6, 0);
    row->setSpacing(8);
    const auto action = [&](Glyph g, const QString& text, auto slot) {
        auto* b = new QPushButton(theme::icon(g), QLatin1Char(' ') + text, actions_);
        connect(b, &QPushButton::clicked, this, slot);
        row->addWidget(b);
        return b;
    };
    action(Glyph::Play, tr("Play"), &RecordingsPage::play)->setObjectName(QStringLiteral("primary"));
    action(Glyph::Folder, tr("Show in folder"), &RecordingsPage::openFolder);
    action(Glyph::Rename, tr("Rename"), &RecordingsPage::rename);
    convert_ = action(Glyph::Convert, tr("Convert to MP4"), [this] { controller_.remuxFile(current(), pc::Container::Mp4); });
    convert_->setToolTip(tr("Copies the streams into an MP4 file without re-encoding. The original stays."));
    action(Glyph::Check, tr("Verify"), [this] { controller_.verifyFile(current()); });
    row->addStretch(1);
    action(Glyph::Delete, tr("Delete"), &RecordingsPage::remove);
    root->addWidget(actions_);

    connect(folder, &QPushButton::clicked, this, [this] {
        const auto dir = QString::fromStdWString(controller_.settings().recording.outputDir.wstring());
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    connect(&store_, &HistoryStore::changed, this, [this] { if (isVisible()) rebuild(); });
    connect(&controller_, &Controller::stateChanged, this, &RecordingsPage::updateButtons);
    connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged, this, &RecordingsPage::updateButtons);
    connect(list_, &QListView::activated, this, &RecordingsPage::play);
    connect(new QShortcut(QKeySequence(Qt::Key_F2), list_, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, &RecordingsPage::rename);
    connect(new QShortcut(QKeySequence(Qt::Key_Delete), list_, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, &RecordingsPage::remove);
    connect(list_, &QListView::customContextMenuRequested, this, [this](const QPoint& at) {
        if (!list_->indexAt(at).isValid()) return;
        QMenu menu;
        menu.addAction(tr("Play"), this, &RecordingsPage::play);
        menu.addAction(tr("Show in folder"), this, &RecordingsPage::openFolder);
        menu.addAction(tr("Rename"), this, &RecordingsPage::rename);
        menu.addSeparator();
        menu.addAction(tr("Delete"), this, &RecordingsPage::remove);
        menu.exec(list_->viewport()->mapToGlobal(at));
    });
}

void RecordingsPage::showMessage(Banner::Level level, const QString& text) { banner_->present(level, text); }

void RecordingsPage::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    store_.refresh(QString::fromStdWString(controller_.settings().recording.outputDir.wstring()));
}

void RecordingsPage::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    model_->clear();
    store_.releaseThumbnails();
}

QString RecordingsPage::current() const { return list_->currentIndex().data(PathRole).toString(); }

void RecordingsPage::select(const QString& path) {
    const auto wanted = QDir::cleanPath(QDir::fromNativeSeparators(path));
    for (int i = 0; i < model_->rowCount(); ++i)
        if (model_->index(i, 0).data(PathRole).toString().compare(wanted, Qt::CaseInsensitive) == 0) list_->setCurrentIndex(model_->index(i, 0));
}

void RecordingsPage::rebuild() {
    const QString selected = current();
    const auto& items = store_.items();
    const QLocale locale;
    double bytes = 0;
    model_->setRowCount(int(items.size()));
    for (int i = 0; i < items.size(); ++i) {
        const auto& r = items[i];
        auto* item = model_->item(i);
        if (!item) model_->setItem(i, item = new QStandardItem);
        item->setText(QFileInfo(r.path).fileName());
        item->setData(r.path, PathRole);
        item->setData(r.thumbnail, Qt::DecorationRole);
        const bool whole = std::abs(r.fps - std::round(r.fps)) < 0.01;
        item->setData(tr("%1 × %2  ·  %3 FPS  ·  %4  ·  %5").arg(r.size.width()).arg(r.size.height()).arg(r.fps, 0, 'f', whole ? 0 : 2).arg(r.codec, formatBytes(double(r.bytes))), MetaRole);
        item->setData(locale.toString(r.date, QLocale::ShortFormat), DateRole);
        item->setData(formatDuration(r.duration), DurationRole);
        item->setToolTip(QDir::toNativeSeparators(r.path));
        bytes += double(r.bytes);
    }
    total_->setText(items.isEmpty() ? QString() : tr("%n file(s), %1", nullptr, int(items.size())).arg(formatBytes(bytes)));
    if (items.size() == 1) total_->setText(tr("1 file, %1").arg(formatBytes(bytes)));
    else if (!items.isEmpty()) total_->setText(tr("%1 files, %2").arg(items.size()).arg(formatBytes(bytes)));
    empty_->setVisible(items.isEmpty());
    list_->setVisible(!items.isEmpty());
    if (!selected.isEmpty()) select(selected);
    if (!list_->currentIndex().isValid() && !items.isEmpty()) list_->setCurrentIndex(model_->index(0, 0));
    updateButtons();
}

void RecordingsPage::updateButtons() {
    const auto path = current();
    actions_->setVisible(!path.isEmpty());
    convert_->setEnabled(controller_.state() == Controller::State::Idle && !path.endsWith(QLatin1String(".mp4"), Qt::CaseInsensitive));
}

void RecordingsPage::play() {
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(current()))) showMessage(Banner::Error, tr("No program is installed that can play this file."));
}

void RecordingsPage::openFolder() {
    QProcess p;
    p.setProgram(QStringLiteral("explorer.exe"));
    p.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(QDir::toNativeSeparators(current())));
    p.startDetached();
}

void RecordingsPage::rename() {
    const auto path = current();
    if (path.isEmpty()) return;
    bool ok = false;
    const auto name = QInputDialog::getText(this, tr("Rename recording"), tr("New name"), QLineEdit::Normal, QFileInfo(path).completeBaseName(), &ok);
    QString error;
    if (ok && !store_.rename(path, name, &error)) showMessage(Banner::Error, error);
}

void RecordingsPage::remove() {
    const auto path = current();
    if (path.isEmpty()) return;
    QMessageBox box(QMessageBox::NoIcon, tr("Delete recording"), tr("Move \"%1\" to the Recycle Bin?").arg(QFileInfo(path).fileName()), QMessageBox::Cancel, this);
    auto* yes = box.addButton(tr("Move to Recycle Bin"), QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    QString error;
    if (box.clickedButton() == yes && !store_.moveToTrash(path, &error)) showMessage(Banner::Error, error);
}
