// SPDX-License-Identifier: MIT
#include <QApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace {

constexpr int kWidth = 800;
constexpr int kHeight = 600;

uint64_t image_hash(const QImage &image)
{
	uint64_t hash = UINT64_C(1469598103934665603);
	for (int y = 0; y < image.height(); ++y) {
		for (int x = 0; x < image.width(); ++x) {
			const QRgb pixel = image.pixel(x, y);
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

class WorkloadWidget final : public QWidget {
public:
	WorkloadWidget(QString scene, int frames, int interval_ms,
		       int startup_ms, int settle_ms)
		: scene_(std::move(scene)), frames_(frames), interval_ms_(interval_ms),
		  startup_ms_(startup_ms), settle_ms_(settle_ms),
		  canvas_(kWidth, kHeight, QImage::Format_RGB32),
		  alpha_source_(192, 144, QImage::Format_ARGB32_Premultiplied)
	{
		setAttribute(Qt::WA_OpaquePaintEvent);
		setAttribute(Qt::WA_NativeWindow);
		setFixedSize(kWidth, kHeight);
		setWindowTitle(QStringLiteral("wildcat-qt6-workload"));

		canvas_.fill(qRgb(11, 19, 31));
		QImage tile_image(96, 96, QImage::Format_RGB32);
		for (int y = 0; y < tile_image.height(); ++y) {
			for (int x = 0; x < tile_image.width(); ++x) {
				tile_image.setPixel(x, y,
					qRgb((x * 3 + y) & 0xff,
					     (x + y * 5) & 0xff,
					     (x * 7 + y * 11) & 0xff));
			}
		}
		tile_ = QPixmap::fromImage(tile_image);

		for (int y = 0; y < alpha_source_.height(); ++y) {
			for (int x = 0; x < alpha_source_.width(); ++x) {
				const int alpha = 32 + ((x * 5 + y * 3) % 192);
				alpha_source_.setPixelColor(x, y,
					QColor((x * 13) & 0xff, (y * 17) & 0xff,
					       ((x + y) * 9) & 0xff, alpha));
			}
		}

		render_frame(0, QRect(0, 0, kWidth, kHeight), true);
	}

	void start()
	{
		elapsed_.start();
		QTimer::singleShot(startup_ms_, this, [this] {
			workload_elapsed_.start();
			advance();
		});
	}

protected:
	void paintEvent(QPaintEvent *event) override
	{
		QPainter painter(this);
		for (const QRect &rect : event->region())
			painter.drawImage(rect, canvas_, rect);
		++paint_count_;
	}

private:
	QRect dirty_rect(int frame) const
	{
		static constexpr int sizes[] = {4, 8, 16, 32, 64, 128, 256, 512};
		if ((frame % 17) == 16)
			return QRect(0, 0, kWidth, kHeight);
		const int size = sizes[frame % (sizeof(sizes) / sizeof(sizes[0]))];
		const int width = std::min(size, kWidth);
		const int height = std::min(size, kHeight);
		const uint32_t seed = UINT32_C(0x9e3779b9) * (frame + 1) +
			UINT32_C(0x7f4a7c15);
		const int x = static_cast<int>((seed >> 3) % (kWidth - width + 1));
		const int y = static_cast<int>((seed >> 13) % (kHeight - height + 1));
		return QRect(x, y, width, height);
	}

	void render_dirty(int frame, const QRect &rect)
	{
		QPainter painter(&canvas_);
		const QColor color((frame * 47 + 19) & 0xff,
				   (frame * 89 + 31) & 0xff,
				   (frame * 131 + 7) & 0xff);
		painter.fillRect(rect, color);
		painter.setPen(QColor(255 - color.red(), 255 - color.green(),
					255 - color.blue()));
		painter.drawRect(rect.adjusted(0, 0, -1, -1));
	}

	void render_full(int frame)
	{
		QPainter painter(&canvas_);
		painter.fillRect(canvas_.rect(), QColor((frame * 5) & 0xff,
						   (frame * 11) & 0xff,
						   (frame * 17) & 0xff));
		const int x = (frame * 23) % (kWidth - 96);
		const int y = (frame * 19) % (kHeight - 96);
		painter.drawPixmap(x, y, tile_);
	}

	void render_fill_copy(int frame)
	{
		QPainter painter(&canvas_);
		painter.fillRect(canvas_.rect(), QColor(8, 14, 24));
		for (int i = 0; i < 48; ++i) {
			const int x = (i * 71 + frame * 3) % (kWidth - 48);
			const int y = (i * 43 + frame * 5) % (kHeight - 32);
			painter.fillRect(x, y, 48, 32,
				QColor((i * 29) & 0xff, (i * 61) & 0xff,
				       (i * 97) & 0xff));
		}
		painter.drawPixmap(40 + (frame % 120), 60, tile_);
		painter.end();

		const QImage snapshot = canvas_.copy(QRect(80, 100, 480, 320));
		QPainter copy_painter(&canvas_);
		copy_painter.drawImage(120, 150, snapshot);
	}

	void render_text(int frame)
	{
		QPainter painter(&canvas_);
		painter.fillRect(canvas_.rect(), QColor(238, 238, 232));
		QFont font(QStringLiteral("DejaVu Sans"));
		font.setPixelSize(18);
		font.setHintingPreference(QFont::PreferFullHinting);
		painter.setFont(font);
		painter.setPen(QColor(23, 31, 47));
		painter.setRenderHint(QPainter::TextAntialiasing, true);
		for (int y = 40; y < 420; y += 28)
			painter.drawText(24, y,
				QStringLiteral("Wildcat raster text %1 / frame %2")
					.arg(y / 28).arg(frame));

		painter.setRenderHint(QPainter::TextAntialiasing, false);
		painter.setPen(QColor(73, 73, 73));
		for (int y = 450; y < 580; y += 25)
			painter.drawText(24, y,
				QStringLiteral("grayscale/control text %1").arg(y));
	}

	void render_composite(int frame)
	{
		QPainter painter(&canvas_);
		painter.fillRect(canvas_.rect(), QColor(17, 39, 63));
		for (int i = 0; i < 12; ++i) {
			painter.fillRect((i * 83) % kWidth, (i * 59) % kHeight,
					  180, 110,
					  QColor((i * 37) & 0xff, (i * 71) & 0xff,
						 (i * 101) & 0xff));
		}
		painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
		const int x = (frame * 17) % (kWidth - alpha_source_.width());
		const int y = (frame * 13) % (kHeight - alpha_source_.height());
		painter.drawImage(x, y, alpha_source_);
		painter.drawImage(kWidth - x - alpha_source_.width(),
				  kHeight - y - alpha_source_.height(), alpha_source_);
	}

	void render_frame(int frame, const QRect &rect, bool initialize)
	{
		if (initialize) {
			QPainter painter(&canvas_);
			painter.fillRect(canvas_.rect(), QColor(11, 19, 31));
		}

		if (scene_ == QStringLiteral("dirty"))
			render_dirty(frame, rect);
		else if (scene_ == QStringLiteral("full"))
			render_full(frame);
		else if (scene_ == QStringLiteral("fill-copy"))
			render_fill_copy(frame);
		else if (scene_ == QStringLiteral("text"))
			render_text(frame);
		else if (scene_ == QStringLiteral("composite"))
			render_composite(frame);
		else {
			render_full(frame);
			render_fill_copy(frame);
			render_text(frame);
			render_composite(frame);
			render_dirty(frame, rect);
		}
	}

	void advance()
	{
		if (frame_ >= frames_) {
			QTimer::singleShot(settle_ms_, this, [this] { verify(); });
			return;
		}

		const QRect rect = scene_ == QStringLiteral("dirty") ?
			dirty_rect(frame_) : QRect(0, 0, kWidth, kHeight);
		render_frame(frame_, rect, false);
		update(rect);
		++frame_;
		QTimer::singleShot(interval_ms_, this, [this] { advance(); });
	}

	void verify()
	{
		QCoreApplication::processEvents();
		QScreen *screen = windowHandle() ? windowHandle()->screen() :
			QGuiApplication::primaryScreen();
		const QImage captured = screen->grabWindow(winId(), 0, 0,
						     kWidth, kHeight).toImage()
			.convertToFormat(QImage::Format_RGB32);
		const uint64_t expected_hash = image_hash(canvas_);
		const uint64_t captured_hash = image_hash(captured);
		int mismatches = 0;
		int first_x = -1;
		int first_y = -1;
		if (captured.size() != canvas_.size()) {
			mismatches = kWidth * kHeight;
		} else {
			for (int y = 0; y < kHeight; ++y) {
				for (int x = 0; x < kWidth; ++x) {
					if ((captured.pixel(x, y) & 0x00ffffffU) !=
					    (canvas_.pixel(x, y) & 0x00ffffffU)) {
						if (!mismatches) {
							first_x = x;
							first_y = y;
						}
						++mismatches;
					}
				}
			}
		}

		const bool pass = mismatches == 0 && captured_hash == expected_hash;
		const qint64 workload_us = workload_elapsed_.nsecsElapsed() / 1000;
		const QRect geometry = screen->geometry();
		std::printf("RESULT %s scene=%s frames=%d paints=%d "
			    "hash=%016llx expected=%016llx mismatches=%d "
			    "first=%d,%d elapsed_ms=%lld workload_us=%lld "
			    "qt=%s platform=%s "
			    "dpr=%.2f screen=%dx%d\n",
			    pass ? "PASS" : "FAIL", scene_.toUtf8().constData(),
			    frames_, paint_count_,
			    static_cast<unsigned long long>(captured_hash),
			    static_cast<unsigned long long>(expected_hash), mismatches,
			    first_x, first_y, static_cast<long long>(elapsed_.elapsed()),
			    static_cast<long long>(workload_us),
			    qVersion(), QGuiApplication::platformName().toUtf8().constData(),
			    devicePixelRatioF(), geometry.width(), geometry.height());
		std::fflush(stdout);
		QCoreApplication::exit(pass ? 0 : 2);
	}

	QString scene_;
	int frames_;
	int interval_ms_;
	int startup_ms_;
	int settle_ms_;
	int frame_ = 0;
	int paint_count_ = 0;
	QImage canvas_;
	QImage alpha_source_;
	QPixmap tile_;
	QElapsedTimer elapsed_;
	QElapsedTimer workload_elapsed_;
};

} // namespace

int main(int argc, char **argv)
{
	QApplication app(argc, argv);
	QCoreApplication::setApplicationName(QStringLiteral("wildcat-qt6-workload"));

	QCommandLineParser parser;
	parser.addHelpOption();
	parser.addOption({QStringLiteral("scene"),
		QStringLiteral("Scene: dirty, full, fill-copy, text, composite, or all."),
		QStringLiteral("name"), QStringLiteral("all")});
	parser.addOption({QStringLiteral("frames"), QStringLiteral("Frame count."),
		QStringLiteral("count"), QStringLiteral("90")});
	parser.addOption({QStringLiteral("interval-ms"),
		QStringLiteral("Milliseconds between scheduled updates."),
		QStringLiteral("ms"), QStringLiteral("8")});
	parser.addOption({QStringLiteral("startup-ms"),
		QStringLiteral("Milliseconds before the measured first update."),
		QStringLiteral("ms"), QStringLiteral("150")});
	parser.addOption({QStringLiteral("settle-ms"),
		QStringLiteral("Milliseconds before final capture and comparison."),
		QStringLiteral("ms"), QStringLiteral("200")});
	parser.process(app);

	bool frames_ok = false;
	bool interval_ok = false;
	bool startup_ok = false;
	bool settle_ok = false;
	const int frames = parser.value(QStringLiteral("frames")).toInt(&frames_ok);
	const int interval_ms = parser.value(QStringLiteral("interval-ms"))
		.toInt(&interval_ok);
	const int startup_ms = parser.value(QStringLiteral("startup-ms"))
		.toInt(&startup_ok);
	const int settle_ms = parser.value(QStringLiteral("settle-ms"))
		.toInt(&settle_ok);
	const QString scene = parser.value(QStringLiteral("scene"));
	const QStringList scenes = {QStringLiteral("dirty"), QStringLiteral("full"),
		QStringLiteral("fill-copy"), QStringLiteral("text"),
		QStringLiteral("composite"), QStringLiteral("all")};
	if (!frames_ok || frames <= 0 || !interval_ok || interval_ms < 0 ||
	    !startup_ok || startup_ms < 0 || !settle_ok || settle_ms < 0 ||
	    !scenes.contains(scene)) {
		std::fprintf(stderr,
			     "invalid scene/frame/interval/startup/settle option\n");
		return 64;
	}

	WorkloadWidget widget(scene, frames, interval_ms, startup_ms, settle_ms);
	widget.show();
	widget.start();
	return app.exec();
}
