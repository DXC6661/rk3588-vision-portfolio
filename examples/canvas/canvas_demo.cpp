// Qt 5 / C++14. Standalone extraction of the project's video display geometry.
// No input files, device access, network or model dependencies.
#include <QApplication>
#include <QImage>
#include <QPainter>
#include <QWidget>
#include <algorithm>
#include <cstdio>

static QRectF coverRect(QSize viewport, QSize source) {
    if (viewport.isEmpty() || source.isEmpty()) return {};
    const double scale = std::max(double(viewport.width()) / source.width(),
                                  double(viewport.height()) / source.height());
    const QSizeF scaled(source.width() * scale, source.height() * scale);
    return QRectF(QPointF((viewport.width() - scaled.width()) / 2,
                          (viewport.height() - scaled.height()) / 2), scaled);
}

class Canvas final : public QWidget {
    QImage frame{640, 360, QImage::Format_RGB32};
public:
    Canvas() {
        const char* colors[] = {"#183247", "#176776", "#219996", "#eab84c", "#df6a4c"};
        QPainter p(&frame);
        for (int i = 0; i < 5; ++i)
            p.fillRect(i * 128, 0, 128, 360, QColor(colors[i]));
        p.setPen(QPen(Qt::white, 4));
        p.drawEllipse(QPointF(320, 180), 116, 116);
        resize(800, 450);
        setWindowTitle("Qt | Resize to observe the center crop");
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.drawImage(coverRect(size(), frame.size()), frame);
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains("--check")) {
        const QSize source(640, 360);
        if (coverRect({800, 450}, source) != QRectF(0, 0, 800, 450)) return 1;
        if (coverRect({360, 360}, source) != QRectF(-140, 0, 640, 360)) return 2;
        if (coverRect({640, 240}, source) != QRectF(0, -60, 640, 360)) return 3;
        if (!coverRect({640, 360}, {}).isEmpty()) return 4;
        Canvas canvas;
        canvas.resize(360, 360);
        QImage output(canvas.size(), QImage::Format_RGB32);
        output.fill(Qt::black);
        canvas.render(&output);
        if (output.pixelColor(180, 180) != QColor("#219996")) return 5;
        std::puts("PASS: 4 geometry checks + 1 offscreen render");
        return 0;
    }
    Canvas canvas;
    canvas.show();
    return app.exec();
}
