// SPDX-License-Identifier: MIT
#include <QAbstractTableModel>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCommandLineParser>
#include <QDialog>
#include <QElapsedTimer>
#include <QEvent>
#include <QFormLayout>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOptionGraphicsItem>
#include <QTabWidget>
#include <QTableView>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>

namespace {

constexpr int kModelRows = 1000000;
constexpr int kModelColumns = 8;
constexpr int kGraphicsColumns = 400;
constexpr int kGraphicsRows = 250;
constexpr int kGraphicsItems = kGraphicsColumns * kGraphicsRows;
constexpr int kGraphicsSpacing = 32;

uint64_t image_hash(const QImage &image)
{
	uint64_t hash = UINT64_C(1469598103934665603);

	for (int y = 0; y < image.height(); ++y) {
		const auto *line = reinterpret_cast<const QRgb *>(
			image.constScanLine(y));
		for (int x = 0; x < image.width(); ++x) {
			const QRgb pixel = line[x];
			const unsigned char bytes[] = {
				static_cast<unsigned char>(qRed(pixel)),
				static_cast<unsigned char>(qGreen(pixel)),
				static_cast<unsigned char>(qBlue(pixel)),
			};

			for (unsigned char byte : bytes) {
				hash ^= byte;
				hash *= UINT64_C(1099511628211);
			}
		}
	}
	return hash;
}

uint64_t combine_hash(uint64_t hash, uint64_t value)
{
	for (unsigned int shift = 0; shift < 64; shift += 8) {
		hash ^= static_cast<unsigned char>(value >> shift);
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

class LargeTableModel final : public QAbstractTableModel {
public:
	explicit LargeTableModel(QObject *parent) : QAbstractTableModel(parent) {}

	int rowCount(const QModelIndex &parent = QModelIndex()) const override
	{
		return parent.isValid() ? 0 : kModelRows;
	}

	int columnCount(const QModelIndex &parent = QModelIndex()) const override
	{
		return parent.isValid() ? 0 : kModelColumns;
	}

	QVariant data(const QModelIndex &index, int role) const override
	{
		if (!index.isValid())
			return {};
		if (role == Qt::DisplayRole) {
			const uint32_t value = static_cast<uint32_t>(index.row()) *
				UINT32_C(2654435761) +
				static_cast<uint32_t>(index.column()) * 97U;

			return QStringLiteral("row %1 / column %2 / %3")
				.arg(index.row()).arg(index.column())
				.arg(value & UINT32_C(0x00ffffff), 6, 16,
				     QLatin1Char('0'));
		}
		if (role == Qt::TextAlignmentRole)
			return static_cast<int>(Qt::AlignVCenter |
				(index.column() == 0 ? Qt::AlignRight : Qt::AlignLeft));
		if (role == Qt::BackgroundRole && (index.row() & 7) == 3)
			return QColor(231, 239, 247);
		if (role == Qt::ForegroundRole && index.column() == 0)
			return QColor(33, 55, 77);
		if (role == Qt::CheckStateRole && index.column() == 7)
			return (index.row() & 1) ? Qt::Checked : Qt::Unchecked;
		return {};
	}

	QVariant headerData(int section, Qt::Orientation orientation,
			    int role) const override
	{
		if (role != Qt::DisplayRole)
			return {};
		if (orientation == Qt::Horizontal)
			return QStringLiteral("Field %1").arg(section);
		return QString::number(section);
	}

	Qt::ItemFlags flags(const QModelIndex &index) const override
	{
		if (!index.isValid())
			return Qt::NoItemFlags;
		return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
	}
};

class SceneCell final : public QGraphicsItem {
public:
	explicit SceneCell(uint32_t id) : id_(id) {}

	QRectF boundingRect() const override
	{
		return QRectF(0.0, 0.0, 5.0, 5.0);
	}

	void paint(QPainter *painter, const QStyleOptionGraphicsItem *,
		   QWidget *) override
	{
		const uint32_t value = id_ * UINT32_C(2654435761);

		painter->fillRect(QRectF(0.0, 0.0, 5.0, 5.0),
			QColor((value >> 16) & 0xff, (value >> 8) & 0xff,
			       value & 0xff));
	}

private:
	uint32_t id_;
};

class ComplexWindow final : public QMainWindow {
public:
	ComplexWindow(QString scene, int steps, int interval_ms, int startup_ms,
		      int settle_ms, int samples)
		: scene_(std::move(scene)), steps_(steps), interval_ms_(interval_ms),
		  startup_ms_(startup_ms), settle_ms_(settle_ms), samples_(samples)
	{
		QElapsedTimer setup;

		setup.start();
		setWindowTitle(QStringLiteral("Wildcat Qt6 complex workload"));
		setGeometry(20, 20, 1100, 760);
		build_dashboard();
		build_model_view();
		build_graphics_view();
		build_dialogs();
		setCentralWidget(tabs_);
		setup_ms_ = setup.elapsed();
	}

	void start()
	{
		show();
		for (QDialog *dialog : dialogs_)
			dialog->show();
		QTimer::singleShot(startup_ms_, this, [this] { begin_sample(); });
	}

protected:
	bool event(QEvent *event) override
	{
		if (event->type() == QEvent::Paint)
			++paint_events_;
		return QMainWindow::event(event);
	}

private:
	void build_dashboard()
	{
		auto *page = new QWidget;
		auto *grid = new QGridLayout(page);
		auto *controls = new QGroupBox(QStringLiteral("Interactive controls"));
		auto *form = new QFormLayout(controls);

		status_ = new QLabel(QStringLiteral("Ready"));
		line_edit_ = new QLineEdit(QStringLiteral("Wildcat release workload"));
		line_edit_->setReadOnly(true);
		combo_ = new QComboBox;
		combo_->addItems({QStringLiteral("Raster"), QStringLiteral("Model"),
				  QStringLiteral("Graphics"), QStringLiteral("Resize")});
		spin_ = new QSpinBox;
		spin_->setRange(0, 1000000);
		slider_ = new QSlider(Qt::Horizontal);
		slider_->setRange(0, 1000);
		check_ = new QCheckBox(QStringLiteral("Deterministic update"));
		progress_ = new QProgressBar;
		progress_->setRange(0, 1000);
		form->addRow(QStringLiteral("Status"), status_);
		form->addRow(QStringLiteral("Text"), line_edit_);
		form->addRow(QStringLiteral("Mode"), combo_);
		form->addRow(QStringLiteral("Index"), spin_);
		form->addRow(QStringLiteral("Position"), slider_);
		form->addRow(check_);
		form->addRow(QStringLiteral("Progress"), progress_);

		auto *buttons = new QGroupBox(QStringLiteral("Widget grid"));
		auto *button_grid = new QGridLayout(buttons);
		for (int row = 0; row < 8; ++row) {
			for (int column = 0; column < 6; ++column) {
				auto *button = new QPushButton(
					QStringLiteral("Action %1").arg(row * 6 + column));
				button->setCheckable(true);
				buttons_.push_back(button);
				button_grid->addWidget(button, row, column);
			}
		}

		text_ = new QTextEdit;
		text_->setReadOnly(true);
		QString text;
		for (int i = 0; i < 500; ++i)
			text += QStringLiteral("Deterministic text line %1: "
				"Wildcat backing-store update.\n").arg(i);
		text_->setPlainText(text);

		grid->addWidget(controls, 0, 0);
		grid->addWidget(buttons, 0, 1);
		grid->addWidget(text_, 1, 0, 1, 2);
		tabs_->addTab(page, QStringLiteral("Widgets"));
		dashboard_page_ = page;
	}

	void build_model_view()
	{
		model_ = new LargeTableModel(this);
		table_ = new QTableView;
		table_->setModel(model_);
		table_->setAlternatingRowColors(true);
		table_->setShowGrid(true);
		table_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
		table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
		table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
		table_->verticalHeader()->setDefaultSectionSize(22);
		table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
		table_->horizontalHeader()->setDefaultSectionSize(210);
		table_->setSelectionBehavior(QAbstractItemView::SelectRows);
		tabs_->addTab(table_, QStringLiteral("1M-row model"));
	}

	void build_graphics_view()
	{
		graphics_scene_ = new QGraphicsScene(this);
		graphics_scene_->setSceneRect(0.0, 0.0,
			kGraphicsColumns * kGraphicsSpacing,
			kGraphicsRows * kGraphicsSpacing);
		graphics_scene_->setItemIndexMethod(QGraphicsScene::NoIndex);
		if (scene_ == QStringLiteral("graphics-scroll") ||
		    scene_ == QStringLiteral("all")) {
			for (int i = 0; i < kGraphicsItems; ++i) {
				auto *item = new SceneCell(static_cast<uint32_t>(i));
				item->setPos((i % kGraphicsColumns) * kGraphicsSpacing,
					     (i / kGraphicsColumns) * kGraphicsSpacing);
				graphics_scene_->addItem(item);
			}
			graphics_items_ = kGraphicsItems;
			/* About two cells per BSP leaf for the 100K-item grid. */
			graphics_scene_->setBspTreeDepth(17);
			graphics_scene_->setItemIndexMethod(QGraphicsScene::BspTreeIndex);
		}
		graphics_view_ = new QGraphicsView(graphics_scene_);
		graphics_view_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
		graphics_view_->setRenderHint(QPainter::Antialiasing, false);
		graphics_view_->setViewportUpdateMode(QGraphicsView::MinimalViewportUpdate);
		graphics_view_->setOptimizationFlag(QGraphicsView::DontSavePainterState,
						   true);
		graphics_view_->setInteractive(false);
		tabs_->addTab(graphics_view_, QStringLiteral("100K-item scene"));
	}

	void build_dialogs()
	{
		for (int dialog_index = 0; dialog_index < 2; ++dialog_index) {
			auto *dialog = new QDialog(this);
			auto *layout = new QVBoxLayout(dialog);
			auto *label = new QLabel(QStringLiteral("Modeless dialog %1")
						 .arg(dialog_index + 1));
			auto *list = new QListWidget;

			dialog->setWindowTitle(QStringLiteral("Wildcat dialog %1")
						.arg(dialog_index + 1));
			dialog->setModal(false);
			for (int i = 0; i < 160; ++i)
				list->addItem(QStringLiteral("Dialog %1 item %2")
					      .arg(dialog_index + 1).arg(i));
			layout->addWidget(label);
			layout->addWidget(list);
			dialog->setGeometry(1160, 40 + dialog_index * 350,
					340 + dialog_index * 40, 280);
			dialogs_.push_back(dialog);
			dialog_lists_.push_back(list);
		}
	}

	void reset_state()
	{
		resize(1100, 760);
		move(20, 20);
		tabs_->setCurrentWidget(dashboard_page_);
		status_->setText(QStringLiteral("Ready"));
		line_edit_->setText(QStringLiteral("Wildcat release workload"));
		combo_->setCurrentIndex(0);
		spin_->setValue(0);
		slider_->setValue(0);
		check_->setChecked(false);
		progress_->setValue(0);
		text_->verticalScrollBar()->setValue(0);
		for (QPushButton *button : buttons_)
			button->setChecked(false);
		table_->clearSelection();
		table_->scrollToTop();
		table_->horizontalScrollBar()->setValue(0);
		graphics_view_->resetTransform();
		graphics_view_->horizontalScrollBar()->setValue(0);
		graphics_view_->verticalScrollBar()->setValue(0);
		for (int i = 0; i < dialogs_.size(); ++i) {
			dialogs_[i]->setGeometry(1160, 40 + i * 350,
						340 + i * 40, 280);
			dialog_lists_[i]->verticalScrollBar()->setValue(0);
			dialogs_[i]->show();
		}
		clearFocus();
		paint_events_ = 0;
	}

	void action_widgets(int step)
	{
		tabs_->setCurrentWidget(dashboard_page_);
		const int value = (step * 137) % 1001;

		status_->setText(QStringLiteral("action %1").arg(step));
		line_edit_->setText(QStringLiteral("value %1 / row %2")
				    .arg(value).arg((step * 8191) % kModelRows));
		combo_->setCurrentIndex(step % combo_->count());
		spin_->setValue((step * 8191) % kModelRows);
		slider_->setValue(value);
		progress_->setValue((value * 17) % 1001);
		check_->setChecked((step & 1) != 0);
		buttons_[(step * 7) % buttons_.size()]->toggle();
		text_->verticalScrollBar()->setValue(
			(step * 113) % std::max(1, text_->verticalScrollBar()->maximum()));
		for (int i = 0; i < dialog_lists_.size(); ++i)
			dialog_lists_[i]->verticalScrollBar()->setValue(
				(step * (17 + i * 6)) % std::max(1,
				dialog_lists_[i]->verticalScrollBar()->maximum()));
	}

	void action_model(int step)
	{
		tabs_->setCurrentWidget(table_);
		const int row = (step * 7919) % kModelRows;
		const int vertical = (static_cast<qint64>(row) *
			table_->verticalScrollBar()->maximum()) / (kModelRows - 1);

		table_->verticalScrollBar()->setValue(vertical);
		table_->horizontalScrollBar()->setValue(
			(step * 37) % std::max(1, table_->horizontalScrollBar()->maximum()));
		if ((step % 9) == 0)
			table_->selectRow(row);
	}

	void action_graphics(int step)
	{
		tabs_->setCurrentWidget(graphics_view_);
		auto *horizontal = graphics_view_->horizontalScrollBar();
		auto *vertical = graphics_view_->verticalScrollBar();

		horizontal->setValue((step * 977) %
			std::max(1, horizontal->maximum()));
		vertical->setValue((step * 1597) %
			std::max(1, vertical->maximum()));
	}

	void action_resize(int step)
	{
		static constexpr std::array<QSize, 5> sizes = {
			QSize(920, 620), QSize(1100, 760), QSize(1024, 700),
			QSize(1120, 800), QSize(980, 680),
		};
		static constexpr std::array<QSize, 4> dialog_sizes = {
			QSize(320, 240), QSize(400, 300), QSize(360, 270),
			QSize(420, 310),
		};

		resize(sizes[step % sizes.size()]);
		tabs_->setCurrentWidget((step & 1) ?
			static_cast<QWidget *>(table_) : dashboard_page_);
		for (int i = 0; i < dialogs_.size(); ++i) {
			dialogs_[i]->resize(dialog_sizes[(step + i) % dialog_sizes.size()]);
			dialogs_[i]->move(1160, 40 + i * 350 + (step % 5) * 3);
		}
	}

	void perform_action(int step)
	{
		if (scene_ == QStringLiteral("widgets"))
			action_widgets(step);
		else if (scene_ == QStringLiteral("model-scroll"))
			action_model(step);
		else if (scene_ == QStringLiteral("graphics-scroll"))
			action_graphics(step);
		else if (scene_ == QStringLiteral("resize"))
			action_resize(step);
		else {
			switch (step % 4) {
			case 0:
				action_widgets(step);
				break;
			case 1:
				action_model(step);
				break;
			case 2:
				action_graphics(step);
				break;
			default:
				action_resize(step);
				break;
			}
		}
	}

	void begin_sample()
	{
		reset_state();
		step_ = 0;
		sample_elapsed_.start();
		QTimer::singleShot(0, this, [this] { advance(); });
	}

	void advance()
	{
		if (step_ >= steps_) {
			QTimer::singleShot(settle_ms_, this, [this] { finish_sample(); });
			return;
		}
		perform_action(step_);
		++step_;
		QTimer::singleShot(interval_ms_, this, [this] { advance(); });
	}

	uint64_t capture_hash() const
	{
		uint64_t hash = UINT64_C(1469598103934665603);
		QScreen *screen = windowHandle() ? windowHandle()->screen() :
			QGuiApplication::primaryScreen();
		const std::array<const QWidget *, 3> windows = {
			this, dialogs_[0], dialogs_[1],
		};

		for (const QWidget *window : windows) {
			const QImage image = screen->grabWindow(window->winId(), 0, 0,
				window->width(), window->height()).toImage()
				.convertToFormat(QImage::Format_RGB32);
			hash = combine_hash(hash, image_hash(image));
			hash = combine_hash(hash, static_cast<uint64_t>(image.width()));
			hash = combine_hash(hash, static_cast<uint64_t>(image.height()));
		}
		return hash;
	}

	void finish_sample()
	{
		QCoreApplication::processEvents();
		const qint64 workload_us = sample_elapsed_.nsecsElapsed() / 1000;
		const uint64_t hash = capture_hash();
		const bool warmup = sample_ == 0;

		if (!warmup && expected_hash_ && hash != expected_hash_) {
			std::fprintf(stderr,
				"screen hash changed: sample=%d got=%016llx expected=%016llx\n",
				sample_, static_cast<unsigned long long>(hash),
				static_cast<unsigned long long>(expected_hash_));
			QCoreApplication::exit(2);
			return;
		}
		if (!warmup && !expected_hash_)
			expected_hash_ = hash;
		std::printf("%s scene=%s sample=%d actions=%d workload_us=%lld "
			    "paints=%llu hash=%016llx\n",
			    warmup ? "WARMUP" : "SAMPLE",
			    scene_.toUtf8().constData(), sample_, steps_,
			    static_cast<long long>(workload_us),
			    static_cast<unsigned long long>(paint_events_),
			    static_cast<unsigned long long>(hash));
		std::fflush(stdout);
		++sample_;
		if (sample_ <= samples_) {
			QTimer::singleShot(settle_ms_, this, [this] { begin_sample(); });
			return;
		}

		std::printf("RESULT PASS scene=%s samples=%d actions=%d "
			    "model_rows=%d model_columns=%d graphics_items=%d "
			    "setup_ms=%lld hash=%016llx qt=%s platform=%s\n",
			    scene_.toUtf8().constData(), samples_, steps_, kModelRows,
			    kModelColumns, graphics_items_,
			    static_cast<long long>(setup_ms_),
			    static_cast<unsigned long long>(expected_hash_), qVersion(),
			    QGuiApplication::platformName().toUtf8().constData());
		std::fflush(stdout);
		QCoreApplication::exit(0);
	}

	QString scene_;
	int steps_;
	int interval_ms_;
	int startup_ms_;
	int settle_ms_;
	int samples_;
	int sample_ = 0;
	int step_ = 0;
	int graphics_items_ = 0;
	qint64 setup_ms_ = 0;
	uint64_t paint_events_ = 0;
	uint64_t expected_hash_ = 0;
	QElapsedTimer sample_elapsed_;
	QTabWidget *tabs_ = new QTabWidget;
	QWidget *dashboard_page_ = nullptr;
	QLabel *status_ = nullptr;
	QLineEdit *line_edit_ = nullptr;
	QComboBox *combo_ = nullptr;
	QSpinBox *spin_ = nullptr;
	QSlider *slider_ = nullptr;
	QCheckBox *check_ = nullptr;
	QProgressBar *progress_ = nullptr;
	QTextEdit *text_ = nullptr;
	QVector<QPushButton *> buttons_;
	LargeTableModel *model_ = nullptr;
	QTableView *table_ = nullptr;
	QGraphicsScene *graphics_scene_ = nullptr;
	QGraphicsView *graphics_view_ = nullptr;
	QVector<QDialog *> dialogs_;
	QVector<QListWidget *> dialog_lists_;
};

} // namespace

int main(int argc, char **argv)
{
	QApplication app(argc, argv);
	QCoreApplication::setApplicationName(
		QStringLiteral("wildcat-qt6-complex-workload"));

	QCommandLineParser parser;
	parser.addHelpOption();
	parser.addOption({QStringLiteral("scene"),
		QStringLiteral("Scene: widgets, model-scroll, graphics-scroll, resize, or all."),
		QStringLiteral("name"), QStringLiteral("all")});
	parser.addOption({QStringLiteral("steps"), QStringLiteral("Actions per sample."),
		QStringLiteral("count"), QStringLiteral("120")});
	parser.addOption({QStringLiteral("samples"),
		QStringLiteral("Measured samples after one warmup."),
		QStringLiteral("count"), QStringLiteral("7")});
	parser.addOption({QStringLiteral("interval-ms"),
		QStringLiteral("Milliseconds between actions."),
		QStringLiteral("ms"), QStringLiteral("1")});
	parser.addOption({QStringLiteral("startup-ms"),
		QStringLiteral("Milliseconds before the warmup."),
		QStringLiteral("ms"), QStringLiteral("200")});
	parser.addOption({QStringLiteral("settle-ms"),
		QStringLiteral("Milliseconds before capture and between samples."),
		QStringLiteral("ms"), QStringLiteral("50")});
	parser.process(app);

	bool steps_ok = false;
	bool samples_ok = false;
	bool interval_ok = false;
	bool startup_ok = false;
	bool settle_ok = false;
	const int steps = parser.value(QStringLiteral("steps")).toInt(&steps_ok);
	const int samples = parser.value(QStringLiteral("samples")).toInt(&samples_ok);
	const int interval_ms = parser.value(QStringLiteral("interval-ms"))
		.toInt(&interval_ok);
	const int startup_ms = parser.value(QStringLiteral("startup-ms"))
		.toInt(&startup_ok);
	const int settle_ms = parser.value(QStringLiteral("settle-ms"))
		.toInt(&settle_ok);
	const QString scene = parser.value(QStringLiteral("scene"));
	const QStringList scenes = {
		QStringLiteral("widgets"), QStringLiteral("model-scroll"),
		QStringLiteral("graphics-scroll"), QStringLiteral("resize"),
		QStringLiteral("all"),
	};
	if (!steps_ok || steps <= 0 || !samples_ok || samples <= 0 ||
	    !interval_ok || interval_ms < 0 || !startup_ok || startup_ms < 0 ||
	    !settle_ok || settle_ms < 0 || !scenes.contains(scene)) {
		std::fprintf(stderr, "invalid complex-workload option\n");
		return 64;
	}

	ComplexWindow window(scene, steps, interval_ms, startup_ms, settle_ms,
			     samples);
	window.start();
	return app.exec();
}
