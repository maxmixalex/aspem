// SPDX-License-Identifier: GPL-2.0-or-later
#include "../session.hpp"

#include <QApplication>
#include <QAction>
#include <QMenu>
#include <QPixmap>
#include <QCloseEvent>
#include <QFileDialog>
#include <QGridLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMainWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>
#include <array>
#include <optional>

namespace {
constexpr unsigned key(unsigned row, unsigned column) {
    return row * 8 + column;
}
struct Key {
    const char* name;
    unsigned code;
    int shortcut;
};
constexpr std::array<Key, 6> softkeys{{
    {"F1", key(0, 0), Qt::Key_F1},
    {"F2", key(1, 1), Qt::Key_F2},
    {"F3", key(0, 1), Qt::Key_F3},
    {"F4", key(0, 2), Qt::Key_F4},
    {"F5", key(0, 3), Qt::Key_F5},
    {"F6", key(1, 3), Qt::Key_F6},
}};
constexpr std::array<Key, 45> keypad{{
    {"Symb", key(1, 0), 0},
    {"Plot", key(2, 1), 0},
    {"Num", key(1, 2), 0},
    {"↑", key(0, 4), Qt::Key_Up},
    {"→", key(1, 4), Qt::Key_Right},
    {"Home", key(2, 0), Qt::Key_Home},
    {"Apps", key(3, 1), 0},
    {"Views", key(2, 2), 0},
    {"←", key(2, 4), Qt::Key_Left},
    {"↓", key(3, 4), Qt::Key_Down},
    {"Vars", key(3, 0), 0},
    {"Math", key(4, 1), 0},
    {"a b/c", key(3, 2), 0},
    {"X,T,θ,N", key(2, 3), 0},
    {"Del", key(3, 3), Qt::Key_Backspace},
    {"SIN", key(4, 0), 0},
    {"COS", key(5, 1), 0},
    {"TAN", key(4, 2), 0},
    {"LN", key(4, 3), 0},
    {"LOG", key(4, 4), 0},
    {"x²", key(5, 0), 0},
    {"xʸ", key(6, 1), 0},
    {"(", key(5, 2), Qt::Key_ParenLeft},
    {")", key(5, 3), Qt::Key_ParenRight},
    {"÷", key(5, 4), Qt::Key_Slash},
    {",", key(6, 0), Qt::Key_Comma},
    {"7", key(7, 1), Qt::Key_7},
    {"8", key(6, 2), Qt::Key_8},
    {"9", key(6, 3), Qt::Key_9},
    {"×", key(6, 4), Qt::Key_Asterisk},
    {"ALPHA", key(7, 0), Qt::Key_Alt},
    {"4", key(8, 1), Qt::Key_4},
    {"5", key(7, 2), Qt::Key_5},
    {"6", key(7, 3), Qt::Key_6},
    {"−", key(7, 4), Qt::Key_Minus},
    {"SHIFT", key(8, 0), Qt::Key_Shift},
    {"1", key(9, 1), Qt::Key_1},
    {"2", key(8, 2), Qt::Key_2},
    {"3", key(8, 3), Qt::Key_3},
    {"+", key(8, 4), Qt::Key_Plus},
    {"ON/C", key(10, 0), Qt::Key_Escape},
    {"0", key(9, 0), Qt::Key_0},
    {".", key(9, 2), Qt::Key_Period},
    {"(−)", key(9, 3), 0},
    {"ENTER", key(9, 4), Qt::Key_Return},
}};

class Window final : public QMainWindow {
  public:
    Window() {
        setWindowTitle("Aspem — HP 39gII");
        auto* central = new QWidget(this);
        auto* layout = new QVBoxLayout(central);
        display_ = new QLabel(central);
        display_->setAlignment(Qt::AlignCenter);
        display_->setMinimumSize(512, 256);
        display_->setStyleSheet("background: #c8d2ad; border: 3px solid #32393b");
        layout->addWidget(display_);
        auto* soft = new QGridLayout;
        for (size_t i = 0; i < softkeys.size(); ++i)
            button(soft, softkeys[i], 0, static_cast<int>(i));
        layout->addLayout(soft);
        auto* grid = new QGridLayout;
        for (size_t i = 0; i < keypad.size(); ++i)
            button(grid, keypad[i], static_cast<int>(i / 5), static_cast<int>(i % 5));
        layout->addLayout(grid);
        setCentralWidget(central);
        auto* file = menuBar()->addMenu("&File");
        auto open = [this, file](const QString& label, aspem::ImageKind kind) {
            connect(file->addAction(label), &QAction::triggered, this, [this, kind] {
                const auto path = QFileDialog::getOpenFileName(this, "Open image");
                if (path.isEmpty())
                    return;
                try {
                    machine_ = aspem::open_machine(kind, path.toStdString());
                    timer_.start();
                    repaint_frame();
                } catch (const std::exception& error) {
                    QMessageBox::critical(this, "Image load failed", error.what());
                }
            });
        };
        open("Open SB image...", aspem::ImageKind::Sb);
        open("Open SRAM image...", aspem::ImageKind::Sram);
        open("Open boot ROM...", aspem::ImageKind::Rom);
        open("Open NAND image...", aspem::ImageKind::Nand);
        connect(file->addAction("Export virtual NAND..."), &QAction::triggered, this, [this] {
            if (!machine_)
                return;
            const auto path = QFileDialog::getSaveFileName(this, "Export virtual NAND");
            if (path.isEmpty())
                return;
            try {
                aspem::export_nand(machine_.get(), path.toStdString());
            } catch (const std::exception& error) {
                QMessageBox::critical(this, "Export failed", error.what());
            }
        });
        auto* execution = menuBar()->addMenu("&Execution");
        connect(execution->addAction("Run"), &QAction::triggered, this, [this] {
            if (machine_)
                timer_.start();
        });
        connect(execution->addAction("Pause"), &QAction::triggered, &timer_, &QTimer::stop);
        timer_.setInterval(10);
        connect(&timer_, &QTimer::timeout, this, [this] {
            if (!machine_ || !aspem_machine_run(machine_.get(), 10000)) {
                timer_.stop();
                statusBar()->showMessage("Execution stopped");
            }
            repaint_frame();
        });
        statusBar()->showMessage("Open a firmware or NAND image; source images stay read-only.");
        repaint_frame();
        setFocusPolicy(Qt::StrongFocus);
        resize(550, 770);
    }

  protected:
    void keyPressEvent(QKeyEvent* event) override {
        if (auto code = lookup(event->key())) {
            if (!event->isAutoRepeat())
                input(*code, true);
            event->accept();
        } else {
            QMainWindow::keyPressEvent(event);
        }
    }
    void keyReleaseEvent(QKeyEvent* event) override {
        if (auto code = lookup(event->key())) {
            if (!event->isAutoRepeat())
                input(*code, false);
            event->accept();
        } else {
            QMainWindow::keyReleaseEvent(event);
        }
    }

  private:
    static std::optional<unsigned> lookup(int host) {
        if (host == Qt::Key_Enter)
            host = Qt::Key_Return;
        for (const auto& k : softkeys)
            if (k.shortcut == host)
                return k.code;
        for (const auto& k : keypad)
            if (k.shortcut && k.shortcut == host)
                return k.code;
        return std::nullopt;
    }
    void button(QGridLayout* grid, const Key& k, int row, int column) {
        auto* b = new QPushButton(QString::fromUtf8(k.name));
        b->setFocusPolicy(Qt::NoFocus);
        b->setMinimumHeight(36);
        grid->addWidget(b, row, column);
        connect(b, &QPushButton::pressed, this, [this, code = k.code] { input(code, true); });
        connect(b, &QPushButton::released, this, [this, code = k.code] { input(code, false); });
    }
    void input(unsigned code, bool pressed) {
        if (machine_) {
            aspem_machine_key(machine_.get(), code, pressed);
            repaint_frame();
        }
    }
    void repaint_frame() {
        std::array<uint8_t, 256 * 128> pixels;
        pixels.fill(255);
        if (machine_)
            aspem_machine_frame(machine_.get(), pixels.data(), pixels.size());
        const QImage image(pixels.data(), 256, 128, 256, QImage::Format_Grayscale8);
        display_->setPixmap(QPixmap::fromImage(
            image.scaled(512, 256, Qt::KeepAspectRatio, Qt::FastTransformation)));
    }
    aspem::Machine machine_{nullptr, &aspem_machine_destroy};
    QLabel* display_{};
    QTimer timer_;
};
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    Window window;
    window.show();
    if (app.arguments().contains("--smoke-test"))
        QTimer::singleShot(0, &app, &QApplication::quit);
    return app.exec();
}
