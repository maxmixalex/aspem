// SPDX-License-Identifier: GPL-2.0-or-later
#include "../session_controls.hpp"
#include "../instruction_view.hpp"
#include "program_editor.hpp"
#include "../hp_inspector.hpp"
#include <QTableWidget>
#include <QHeaderView>
#include <QSpinBox>
#include <QTextBlock>
#include <QClipboard>
#include <QCommandLineParser>
#include <QColorDialog>
#include <QTranslator>
#include <QResizeEvent>
#include <QScreen>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include "faceplate.hpp"
#include <QStyle>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QPushButton>
#include <QSettings>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QVariant>
#include <array>
#include <memory>
#include <optional>

namespace {
using aspem::desktop::ui;
struct Key {
    const char* name;
    const char* id;
    int shortcut;
};
constexpr std::array<Key, 6> softkeys{{
    {"F1", "f1", Qt::Key_F1},
    {"F2", "f2", Qt::Key_F2},
    {"F3", "f3", Qt::Key_F3},
    {"F4", "f4", Qt::Key_F4},
    {"F5", "f5", Qt::Key_F5},
    {"F6", "f6", Qt::Key_F6},
}};
constexpr std::array<Key, 45> keypad{{
    {"Symb", "symb", 0},
    {"Plot", "plot", 0},
    {"Num", "num", 0},
    {"↑", "up", Qt::Key_Up},
    {"→", "right", Qt::Key_Right},
    {"Home", "home", Qt::Key_Home},
    {"Apps", "apps", 0},
    {"Views", "views", 0},
    {"←", "left", Qt::Key_Left},
    {"↓", "down", Qt::Key_Down},
    {"Vars", "vars", 0},
    {"Math", "math", 0},
    {"a b/c", "fraction", 0},
    {"X,T,θ,N", "variable", 0},
    {"Del", "del", Qt::Key_Backspace},
    {"SIN", "sin", 0},
    {"COS", "cos", 0},
    {"TAN", "tan", 0},
    {"LN", "ln", 0},
    {"LOG", "log", 0},
    {"x²", "square", 0},
    {"xʸ", "power", 0},
    {"(", "(", Qt::Key_ParenLeft},
    {")", ")", Qt::Key_ParenRight},
    {"÷", "/", Qt::Key_Slash},
    {",", ",", Qt::Key_Comma},
    {"7", "7", Qt::Key_7},
    {"8", "8", Qt::Key_8},
    {"9", "9", Qt::Key_9},
    {"×", "*", Qt::Key_Asterisk},
    {"ALPHA", "alpha", Qt::Key_Alt},
    {"4", "4", Qt::Key_4},
    {"5", "5", Qt::Key_5},
    {"6", "6", Qt::Key_6},
    {"−", "-", Qt::Key_Minus},
    {"SHIFT", "shift", Qt::Key_Shift},
    {"1", "1", Qt::Key_1},
    {"2", "2", Qt::Key_2},
    {"3", "3", Qt::Key_3},
    {"+", "+", Qt::Key_Plus},
    {"ON/C", "on", Qt::Key_Escape},
    {"0", "0", Qt::Key_0},
    {".", ".", Qt::Key_Period},
    {"(−)", "neg", 0},
    {"ENTER", "enter", Qt::Key_Return},
}};

std::filesystem::path host_path(const QString& path) {
    return std::filesystem::path(path.toStdU16String());
}
QString show_path(const std::filesystem::path& path) {
    return QString::fromStdU16String(path.u16string());
}
QString hex32(uint32_t value) {
    return QStringLiteral("0x%1").arg(value, 8, 16, QLatin1Char('0'));
}
uint32_t parse_address(const QString& text) {
    bool ok = false;
    const auto value = text.toULongLong(&ok, 0);
    if (!ok || value > UINT32_MAX)
        throw std::invalid_argument("Enter a 32-bit address (decimal or 0x hexadecimal)");
    return static_cast<uint32_t>(value);
}

using aspem::desktop::CalculatorKey;
using aspem::desktop::Faceplate;
using aspem::desktop::Lcd;

class LaunchDialog final : public QDialog {
  public:
    explicit LaunchDialog(QWidget* parent) : QDialog(parent) {
        setWindowTitle(ui("Open virtual calculator"));
        auto* form = new QFormLayout(this);
        kind_ = new QComboBox(this);
        kind_->addItem(ui("NAND image"), static_cast<int>(aspem::ImageKind::Nand));
        kind_->addItem(ui("SB firmware"), static_cast<int>(aspem::ImageKind::Sb));
        kind_->addItem(ui("SRAM program"), static_cast<int>(aspem::ImageKind::Sram));
        kind_->addItem(ui("Direct ROM boot"), static_cast<int>(aspem::ImageKind::Rom));
        form->addRow(ui("Boot source"), kind_);
        image_ = path_row(form, ui("Image"));
        ocrom_ = path_row(form, ui("Matching OCROM (64 KiB)"));
        nand_ = path_row(form, ui("Independent NAND (optional)"));
        profile_ = new QComboBox(this);
        profile_->addItems({"legacy", "k9f1g08u0d-cs0", "h27u1g8f2b-cs0"});
        form->addRow(ui("NAND hardware"), profile_);
        format_ = new QComboBox(this);
        format_->addItems({"normalized", "stmp3770-ecc4"});
        form->addRow(ui("NAND format"), format_);
        chip_ = new QLineEdit("0x37b00002", this);
        form->addRow("CHIPID", chip_);
        entry_ = new QLineEdit("0", this);
        form->addRow(ui("SRAM entry"), entry_);
        auto* preset = new QPushButton(ui("Use Rev 17818 Hynix settings"), this);
        preset->setAutoDefault(false);
        form->addRow(preset);
        connect(preset, &QPushButton::clicked, this, [this] {
            kind_->setCurrentIndex(kind_->findData(static_cast<int>(aspem::ImageKind::Nand)));
            profile_->setCurrentText("h27u1g8f2b-cs0");
            format_->setCurrentText("stmp3770-ecc4");
            chip_->setText("0x37b00002");
        });
        auto* note =
            new QLabel(ui("For raw 132 MiB NAND, select the matching profile and stmp3770-ecc4. "
                          "Add your 64 KiB OCROM separately. Inputs are read-only."),
                       this);
        note->setWordWrap(true);
        form->addRow(note);
        auto* buttons =
            new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        form->addRow(buttons);
        connect(kind_, &QComboBox::currentIndexChanged, this, [this] { update_fields(); });
        update_fields();
        resize(660, sizeHint().height());
    }
    aspem::LaunchOptions options() const {
        aspem::LaunchOptions result;
        result.kind = kind();
        result.image = host_path(image_->text());
        if (result.kind != aspem::ImageKind::Rom)
            result.ocrom = host_path(ocrom_->text());
        if (result.kind != aspem::ImageKind::Nand)
            result.nand = host_path(nand_->text());
        result.profile = profile_->currentText().toStdString();
        result.nand_format = format_->currentText().toStdString();
        result.chip_id = parse_address(chip_->text());
        if (result.kind == aspem::ImageKind::Sram)
            result.entry = parse_address(entry_->text());
        return result;
    }

  private:
    aspem::ImageKind kind() const {
        return static_cast<aspem::ImageKind>(kind_->currentData().toInt());
    }
    QLineEdit* path_row(QFormLayout* form, const QString& label) {
        auto* row = new QWidget(this);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* edit = new QLineEdit(row);
        auto* browse = new QPushButton(ui("Browse..."), row);
        layout->addWidget(edit);
        layout->addWidget(browse);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const auto file =
                QFileDialog::getOpenFileName(this, ui("Select input image"), edit->text());
            if (!file.isEmpty())
                edit->setText(file);
        });
        form->addRow(label, row);
        return edit;
    }
    void update_fields() {
        nand_->parentWidget()->setEnabled(kind() != aspem::ImageKind::Nand);
        ocrom_->parentWidget()->setEnabled(kind() != aspem::ImageKind::Rom);
        entry_->setEnabled(kind() == aspem::ImageKind::Sram);
    }
    QComboBox *kind_{}, *profile_{}, *format_{};
    QLineEdit *image_{}, *ocrom_{}, *nand_{}, *chip_{}, *entry_{};
};

class Window final : public QMainWindow {
  public:
    explicit Window(bool persist_layout = false) : persist_layout_(persist_layout) {
        setWindowTitle("Aspem — HP 39gII");
        face_ = new Faceplate(this);
        lcd_ = face_->lcd;
        int index = 0;
        for (const auto& k : softkeys)
            button(k, index++);
        for (const auto& k : keypad)
            button(k, index++);
        setCentralWidget(face_);
        face_->arrange();
        screen_dock_ = new QDockWidget(ui("LCD monitor"), this);
        screen_dock_->setObjectName("LcdMonitor");
        monitor_ = new Lcd(screen_dock_);
        monitor_->setMinimumSize(300, 180);
        screen_dock_->setWidget(monitor_);
        addDockWidget(Qt::RightDockWidgetArea, screen_dock_);
        screen_dock_->hide();
        connect(screen_dock_, &QDockWidget::visibilityChanged, this, [this](bool show) {
            if (show)
                monitor_->capture(machine_.get());
        });
        build_debugger();
        auto* file = menuBar()->addMenu(ui("&File"));
        auto* create = file->addAction(ui("New window"));
        create->setShortcut(QKeySequence::New);
        connect(create, &QAction::triggered, this,
                [this] { guarded([&] { open_window(nullptr); }); });
        auto* open = file->addAction(ui("Open calculator..."));
        open->setShortcut(QKeySequence::Open);
        connect(open, &QAction::triggered, this, [this] { choose_image(); });
        auto* library = file->addAction(ui("Calculator library..."));
        library->setShortcut(QKeySequence("Ctrl+L"));
        connect(library, &QAction::triggered, this, [this] { show_library(); });
        recent_menu_ = file->addMenu(ui("Recent calculators"));
        refresh_recent_menu();
        auto* export_action = file->addAction(ui("Export virtual NAND..."));
        connect(export_action, &QAction::triggered, this, [this] {
            if (!machine_)
                return;
            pause();
            const auto path =
                QFileDialog::getSaveFileName(this, "Export virtual NAND", {}, "NAND image (*.bin)");
            if (!path.isEmpty())
                guarded([&] { aspem::export_nand(machine_.get(), host_path(path)); });
        });
        connect(file->addAction(ui("Save LCD image...")), &QAction::triggered, this, [this] {
            if (!machine_)
                return;
            pause();
            const auto path =
                QFileDialog::getSaveFileName(this, "Save LCD image", {}, "PNG image (*.png)");
            if (!path.isEmpty())
                guarded([&] {
                    QByteArray encoded;
                    QBuffer buffer(&encoded);
                    if (!buffer.open(QIODevice::WriteOnly) || !lcd_->image().save(&buffer, "PNG"))
                        throw std::runtime_error("Unable to encode the PNG image");
                    aspem::write_new_file(host_path(path),
                                          {reinterpret_cast<const uint8_t*>(encoded.constData()),
                                           static_cast<size_t>(encoded.size())});
                });
        });
        save_state_ = file->addAction(ui("Save machine state..."));
        connect(save_state_, &QAction::triggered, this, [this] {
            if (!controls_ || !boot_)
                return;
            pause();
            const auto path = QFileDialog::getSaveFileName(
                this, "Save private machine state (new file)", {}, "Aspem state (*.aspstate)");
            if (!path.isEmpty())
                guarded([&] {
                    controls_->save_portable(*boot_, host_path(path));
                    pending_import_ = false;
                });
        });
        restore_state_ = file->addAction(ui("Restore machine state..."));
        connect(restore_state_, &QAction::triggered, this, [this] {
            if (!controls_ || !boot_)
                return;
            pause();
            const auto path = QFileDialog::getOpenFileName(
                this, "Restore state for the current calculator", {}, "Aspem state (*.aspstate)");
            if (!path.isEmpty())
                guarded([&] { restore_portable(host_path(path)); });
        });
        file->addSeparator();
        storage_ = file->addAction(ui("Browse calculator objects..."));
        connect(storage_, &QAction::triggered, this, [this] {
            if (!controls_ || !boot_ || boot_->options().kind != aspem::ImageKind::Nand)
                return;
            pause();
            guarded([&] { browse_stock(); });
        });
        new_program_ = file->addAction(ui("New Program..."));
        connect(new_program_, &QAction::triggered, this, [this] {
            pause();
            guarded([&] { edit_program(this, {}); });
        });
        import_program_ = file->addAction(ui("Import Program source..."));
        connect(import_program_, &QAction::triggered, this, [this] {
            if (!controls_ || !boot_ || boot_->options().kind != aspem::ImageKind::Nand)
                return;
            pause();
            bool accepted = false;
            const auto name = QInputDialog::getText(
                this, "Import Program",
                "New Program name (1–8 uppercase letters/digits):", QLineEdit::Normal, {},
                &accepted);
            if (!accepted || name.isEmpty())
                return;
            const auto path =
                QFileDialog::getOpenFileName(this, "Open Program source (UTF-16LE, no BOM)", {},
                                             "Text file (*.txt);;All files (*)");
            if (path.isEmpty())
                return;
            guarded([&] {
                const auto bytes = aspem::read_image(host_path(path), aspem::max_program_import);
                import_program(name.toStdString(), bytes);
                QMessageBox::information(this, ui("Program imported"),
                                         ui("Verified by readback. Use Shift → ON/C to save guest "
                                            "data before cold restart or NAND export."));
            });
        });
        fork_ = file->addAction(ui("Fork running state..."));
        connect(fork_, &QAction::triggered, this, [this] {
            if (!controls_)
                return;
            const bool was_running = timer_.isActive();
            pause();
            release_keys();
            guarded([&] {
                auto child = fork_window();
                child->setAttribute(Qt::WA_DeleteOnClose);
                child->show();
                child.release();
            });
            if (was_running && controls_->fault().empty())
                timer_.start();
            refresh();
        });
        file->addSeparator();
        connect(file->addAction(ui("Quit")), &QAction::triggered, this, &QWidget::close);
        auto* execution = menuBar()->addMenu(ui("&Emulation"));
        auto* toolbar = addToolBar(ui("&Emulation"));
        toolbar->setIconSize(QSize(19, 19));
        toolbar->setMovable(false);
        open->setIcon(style()->standardIcon(QStyle::SP_DirOpenIcon));
        toolbar->addAction(open);
        library->setIcon(style()->standardIcon(QStyle::SP_FileDialogListView));
        toolbar->addAction(library);
        toolbar->addSeparator();
        toolbar->setObjectName("ExecutionToolbar");
        auto add = [&](const QString& name, auto action) {
            auto* item = execution->addAction(name);
            toolbar->addAction(item);
            connect(item, &QAction::triggered, this, action);
            return item;
        };
        run_ = add(ui("Run"), [this] {
            if (controls_ && controls_->fault().empty()) {
                timer_.start();
                refresh();
            }
        });
        pause_ = add(ui("Pause"), [this] { pause(); });
        step_ = add(ui("Step"), [this] {
            pause();
            if (controls_)
                guarded([&] { controls_->run(1, false); });
        });
        restart_ = add(ui("Cold restart"), [this] {
            if (!controls_)
                return;
            pause();
            guarded([&] {
                if (!confirm_replace())
                    return;
                controls_->restart();
                host_keys_.fill(false);
                mouse_keys_.fill(false);
                memory_->clear();
                code_->clear();
            });
        });
        run_->setIcon(style()->standardIcon(QStyle::SP_MediaPlay));
        pause_->setIcon(style()->standardIcon(QStyle::SP_MediaPause));
        step_->setIcon(style()->standardIcon(QStyle::SP_MediaSkipForward));
        restart_->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
        auto* checkpoints = execution->addMenu(ui("&Checkpoints"));
        checkpoint_create_ = checkpoints->addAction(ui("Create checkpoint"));
        checkpoint_restore_ = checkpoints->addMenu(ui("Restore checkpoint"));
        checkpoint_drop_ = checkpoints->addMenu(ui("Discard checkpoint"));
        connect(checkpoint_create_, &QAction::triggered, this, [this] {
            if (!controls_)
                return;
            pause();
            release_keys();
            guarded([&] { controls_->checkpoint_create(); });
            refresh_checkpoints();
        });
        connect(checkpoints, &QMenu::aboutToShow, this, [this] { refresh_checkpoints(); });
        auto* debug = menuBar()->addMenu(ui("&Debug"));
        debug->addAction(debug_dock_->toggleViewAction());
        debug->addAction(code_dock_->toggleViewAction());
        debug->addAction(trace_dock_->toggleViewAction());
        auto* view = menuBar()->addMenu(ui("&View"));
        auto* hardware = menuBar()->addMenu(ui("&Hardware"));
        release_keys_ = hardware->addAction(ui("Release all guest keys"));
        connect(release_keys_, &QAction::triggered, this, [this] { release_keys(); });
        usb_ = hardware->addAction(ui("Virtual PC USB cable"));
        usb_->setCheckable(true);
        connect(usb_, &QAction::toggled, this, [this](bool connected) {
            if (controls_)
                guarded([&] { controls_->set_usb(connected); });
        });
        battery_ = hardware->addAction(ui("Battery ADC..."));
        connect(battery_, &QAction::triggered, this, [this] {
            if (!controls_)
                return;
            pause();
            AspemBoardInputs inputs{};
            if (!aspem_machine_board_inputs(machine_.get(), &inputs))
                return;
            bool ok = false;
            const int value =
                QInputDialog::getInt(this, ui("Battery ADC"), ui("Raw input (0–4095)"),
                                     int(inputs.battery_adc), 0, 4095, 1, &ok);
            if (ok)
                guarded([&] { controls_->set_battery(static_cast<unsigned>(value)); });
        });
        auto* storage_menu = menuBar()->addMenu(ui("&Storage"));
        for (auto* item : {storage_, new_program_, import_program_, export_action}) {
            file->removeAction(item);
            storage_menu->addAction(item);
        }
        build_programs();
        debug->addAction(program_dock_->toggleViewAction());
        debug->addAction(variables_dock_->toggleViewAction());
        view->addAction(variables_dock_->toggleViewAction());
        view->addAction(program_dock_->toggleViewAction());
        view->addAction(screen_dock_->toggleViewAction());
        view->addAction(debug_dock_->toggleViewAction());
        view->addAction(code_dock_->toggleViewAction());
        view->addAction(trace_dock_->toggleViewAction());
        view->addSeparator();
        auto* keypadAction = view->addAction(ui("Show keypad"));
        keypadAction->setCheckable(true);
        keypadAction->setChecked(true);
        connect(keypadAction, &QAction::toggled, this, [this](bool show) {
            release_keys();
            face_->compact = !show;
            face_->arrange();
        });
        auto* colors = view->addMenu(ui("LCD colors"));
        auto preset = [this, colors](const QString& name, QColor ink, QColor paper) {
            connect(colors->addAction(name), &QAction::triggered, this,
                    [this, ink, paper] { set_colors(ink, paper); });
        };
        preset(ui("Classic"), QColor("#172020"), QColor("#c2cba9"));
        preset(ui("Grayscale"), Qt::black, Qt::white);
        preset(ui("Night"), QColor("#8aebdb"), QColor("#101e29"));
        connect(colors->addAction(ui("Custom...")), &QAction::triggered, this, [this] {
            auto ink = QColorDialog::getColor(lcd_->ink, this, ui("Dark pixels"));
            if (!ink.isValid())
                return;
            auto paper = QColorDialog::getColor(lcd_->paper, this, ui("Light pixels"));
            if (paper.isValid() && ink != paper)
                set_colors(ink, paper);
        });
        copy_ = view->addAction(ui("Copy LCD"));
        copy_->setShortcut(QKeySequence("Ctrl+Shift+C"));
        connect(copy_, &QAction::triggered, this,
                [this] { QApplication::clipboard()->setImage(lcd_->display_image()); });
        auto* layouts = view->addMenu(ui("Layout"));
        auto* group = new QActionGroup(this);
        group->setExclusive(true);
        calculator_layout_ = layouts->addAction(ui("Calculator"));
        developer_layout_ = layouts->addAction(ui("Developer workbench"));
        for (auto* action : {calculator_layout_, developer_layout_}) {
            action->setCheckable(true);
            group->addAction(action);
        }
        connect(calculator_layout_, &QAction::triggered, this, [this] { apply_layout(false); });
        connect(developer_layout_, &QAction::triggered, this, [this] { apply_layout(true); });
        layouts->addSeparator();
        connect(layouts->addAction(ui("Reset current layout")), &QAction::triggered, this, [this] {
            layout_states_[developer_mode_ ? 1 : 0].clear();
            apply_layout(developer_mode_, true);
        });
        auto* speed = execution->addMenu(ui("Target speed"));
        auto* rateBox = new QComboBox(toolbar);
        rateBox->setAccessibleName(ui("Target speed"));
        rateBox->setFocusPolicy(Qt::NoFocus);
        toolbar->addSeparator();
        toolbar->addWidget(rateBox);
        for (int rate : {25, 50, 100, 200, 400}) {
            auto* action = speed->addAction(QString::number(rate) + "%");
            speed_targets_.addAction(action);
            action->setCheckable(true);
            action->setChecked(rate == 100);
            rateBox->addItem(action->text(), rate);
            connect(action, &QAction::triggered, this, [this, rateBox, rate] {
                speed_percent_ = rate;
                rateBox->setCurrentIndex(rateBox->findData(rate));
            });
        }
        rateBox->setCurrentIndex(2);
        connect(rateBox, &QComboBox::activated, this,
                [this](int index) { speed_targets_.actions().at(index)->trigger(); });
        auto* windows = menuBar()->addMenu(ui("&Window"));
        connect(windows, &QMenu::aboutToShow, this, [windows] {
            windows->clear();
            int i = 0;
            for (auto* w : instances_) {
                auto* item =
                    windows->addAction(QStringLiteral("%1  %2").arg(++i).arg(w->windowTitle()));
                item->setCheckable(true);
                item->setChecked(w->isActiveWindow());
                connect(item, &QAction::triggered, w, [w] {
                    if (w->isMinimized())
                        w->showNormal();
                    w->raise();
                    w->activateWindow();
                });
            }
        });
        auto* help = menuBar()->addMenu(ui("&Help"));
        connect(help->addAction(ui("About Aspem")), &QAction::triggered, this, [this] {
            QMessageBox::about(this, ui("About Aspem"),
                               QStringLiteral("<h3>Aspem %1</h3><p>%2</p><p><a "
                                              "href='https://github.com/maxmixalex/aspem'>GitHub</"
                                              "a> · GPL-2.0-or-later · Qt %3</p>")
                                   .arg(QCoreApplication::applicationVersion(),
                                        ui("Independent HP 39gII emulator. Not affiliated with HP. "
                                           "HP trademarks belong to their respective owners."),
                                        QString::fromLatin1(qVersion())));
        });
        run_->setShortcut(QKeySequence("Ctrl+R"));
        pause_->setShortcut(QKeySequence("Ctrl+P"));
        step_->setShortcut(QKeySequence("Ctrl+T"));
        save_state_->setShortcut(QKeySequence::SaveAs);
        timer_.setTimerType(Qt::PreciseTimer);
        timer_.setInterval(10);
        connect(&timer_, &QTimer::timeout, this, [this] {
            guarded([&] {
                QElapsedTimer wall;
                wall.start();
                // Target nominal slots per 10 ms tick, subject to a UI time budget.
                for (int left = speed_percent_ * 5000; left > 0; left -= 100000) {
                    if (controls_->run(static_cast<uint64_t>(std::min(left, 100000)), true).hit) {
                        timer_.stop();
                        break;
                    }
                    if (wall.elapsed() >= 12)
                        break;
                }
            });
        });
        setFocusPolicy(Qt::StrongFocus);
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* next) {
            if (next && next->window() == this && is_editor(next))
                release_host_keys();
        });
        resize(474, std::min(948, screen()->availableGeometry().height() - 50));
        if (persist_layout_) {
            QSettings settings;
            restore_window_settings(settings);
            restore_recent(settings);
        } else {
            apply_layout(false);
        }
        refresh_checkpoints();
        refresh();
        instances_.append(this);
    }
    ~Window() override {
        instances_.removeAll(this);
    }

    void launch(const QCommandLineParser& args) {
        const QStringList kinds = {"sram", "rom", "sb", "nand"};
        aspem::LaunchOptions options;
        for (int i = 0; i < kinds.size(); ++i) {
            if (!args.isSet(kinds[i]))
                continue;
            if (!options.image.empty())
                throw std::invalid_argument("Choose one boot source");
            options.kind = static_cast<aspem::ImageKind>(i);
            options.image = host_path(args.value(kinds[i]));
        }
        if (args.isSet("programs")) {
            apply_layout(false, true);
            resize(1210, 904);
            splitDockWidget(program_dock_, variables_dock_, Qt::Horizontal);
            variables_dock_->show();
            program_dock_->show();
            program_dock_->raise();
            resizeDocks({program_dock_, variables_dock_}, {406, 327}, Qt::Horizontal);
        } else if (args.isSet("developer")) {
            apply_layout(true);
            if (args.isSet("capture-window"))
                resize(1320, 904);
        }
        if (args.isSet("capture-window") && !args.isSet("developer") && !args.isSet("programs"))
            resize(474, 948);
        if (options.image.empty()) {
            if (args.isSet("restore-state") || args.isSet("ocrom") || args.isSet("nand-image") ||
                args.isSet("entry"))
                throw std::invalid_argument("Missing boot source");
            return;
        }
        if (args.isSet("entry") && options.kind != aspem::ImageKind::Sram)
            throw std::invalid_argument("Entry requires SRAM");
        options.ocrom = host_path(args.value("ocrom"));
        options.nand = host_path(args.value("nand-image"));
        options.profile = args.value("nand-profile").toStdString();
        options.nand_format = args.value("nand-format").toStdString();
        options.chip_id = parse_address(args.value("chip-id"));
        options.entry = parse_address(args.value("entry"));

        load(options, false, host_path(args.value("restore-state")));
        if (!args.isSet("paused") && !args.isSet("capture-window"))
            timer_.start();
        refresh();
    }
    // Exercise the real Qt window and the same native session code, without
    // shipping a proprietary ROM or requiring a connected calculator.
    bool smoke_test() {
        if (!program_dock_->isHidden() || program_dock_->widget()->isEnabled())
            return false;
        if (!calculator_layout_->isChecked() || !debug_dock_->isHidden() ||
            !code_dock_->isHidden() || !trace_dock_->isHidden())
            return false;
        if (face_->keys.size() != 51 || face_->keys[9]->wedge() != 0 ||
            face_->keys[10]->wedge() != 1 || face_->keys[14]->wedge() != 3 ||
            face_->keys[15]->wedge() != 2)
            return false;
        for (auto* key : face_->keys)
            if (!key || key->isHidden())
                return false;
        developer_layout_->trigger();
        if (!developer_layout_->isChecked() ||
            dockWidgetArea(debug_dock_) != Qt::RightDockWidgetArea ||
            dockWidgetArea(code_dock_) != Qt::RightDockWidgetArea ||
            !tabifiedDockWidgets(code_dock_).contains(trace_dock_) || debug_dock_->isHidden())
            return false;
        calculator_layout_->trigger();
        if (!debug_dock_->isHidden() || !code_dock_->isHidden() || !trace_dock_->isHidden())
            return false;
        {
            auto raw = lcd_->image();
            set_colors(Qt::white, Qt::black);
            if (lcd_->display_image().pixelColor(0, 0) != QColor(Qt::black) || lcd_->image() != raw)
                return false;
            auto bytes = aspem::desktop::encode_source(QStringLiteral("π😀\r\nEND;"));
            aspem::desktop::ProgramEditor editor(this, bytes, [](const auto&, const auto&) {});
            if (editor.source_bytes() != bytes ||
                aspem::desktop::decode_source(bytes) != QStringLiteral("π😀\r\nEND;"))
                return false;
        }
        QTemporaryDir temporary;
        if (!temporary.isValid())
            return false;
        {
            // Verify independent per-preset dock states, real QSettings
            // roundtrip, and that secondary windows do not own persistence.
            developer_layout_->trigger();
            addDockWidget(Qt::BottomDockWidgetArea, debug_dock_);
            calculator_layout_->trigger();
            developer_layout_->trigger();
            if (dockWidgetArea(debug_dock_) != Qt::BottomDockWidgetArea)
                return false;
            QSettings settings(temporary.filePath("layout.ini"), QSettings::IniFormat);
            save_window_settings(settings);
            Window restored;
            restored.restore_window_settings(settings);
            if (!restored.developer_layout_->isChecked() ||
                restored.dockWidgetArea(restored.debug_dock_) != Qt::BottomDockWidgetArea ||
                restored.persist_layout_)
                return false;
            restored.calculator_layout_->trigger();
            restored.developer_layout_->trigger();
            if (restored.dockWidgetArea(restored.debug_dock_) != Qt::BottomDockWidgetArea)
                return false;
            settings.setValue("layout/developer", QByteArray("invalid dock layout"));
            restored.restore_window_settings(settings);
            if (!restored.developer_layout_->isChecked() ||
                restored.dockWidgetArea(restored.debug_dock_) != Qt::RightDockWidgetArea)
                return false;
            apply_layout(true, true);
            calculator_layout_->trigger();
        }
        aspem::LaunchOptions options;
        options.kind = aspem::ImageKind::Sram;
        options.image = host_path(temporary.filePath("program.bin"));
        const std::array<uint8_t, 12> program{7, 0, 160, 227, 8, 0, 128, 226, 254, 255, 255, 234};
        {
            std::ofstream file(options.image, std::ios::binary);
            file.write(reinterpret_cast<const char*>(program.data()), program.size());
        }
        load(options, false);
        if (recent_.size() != 1)
            return false;
        {
            QSettings settings(temporary.filePath("recent.ini"), QSettings::IniFormat);
            remember_calculator(options);
            if (recent_.size() != 1)
                return false;
            save_recent(settings);
            Window reopened;
            reopened.restore_recent(settings);
            if (reopened.recent_ != recent_ || reopened.recent_menu_->actions().isEmpty())
                return false;
            reopened.recent_menu_->actions().front()->trigger();
            reopened.pause();
            if (!reopened.machine_ || !reopened.controls_ ||
                reopened.boot_->options().image != options.image ||
                aspem_machine_slots(reopened.machine_.get()) != 0)
                return false;
            auto invalid = recent_.front().toMap();
            invalid["kind"] = 99;
            settings.setValue("recent/calculators", QVariantList{invalid, recent_.front()});
            reopened.restore_recent(settings);
            if (reopened.recent_ != recent_)
                return false;
        }
        if (!machine_ || !controls_ || storage_->isEnabled() || import_program_->isEnabled())
            return false;
        controls_->change_breakpoint(4, true, 0, 0xff, 7);
        const auto run = controls_->run(10, true);
        AspemArmState state{};
        aspem_machine_state(machine_.get(), &state);
        if (!run.hit || run.used != 1 || state.registers[0] != 7 || state.registers[15] != 4)
            return false;
        step_->trigger();
        aspem_machine_state(machine_.get(), &state);
        if (state.registers[0] != 15 || state.registers[15] != 8)
            return false;
        controls_->change_breakpoint(8, true, 0, 0xff, 14);
        const auto skipped = controls_->run(3, true);
        if (skipped.hit || skipped.used != 3)
            return false;
        controls_->change_breakpoint(8, true, 0, 0xff, 15);
        const auto matched = controls_->run(3, true);
        if (!matched.hit || matched.used != 0)
            return false;
        std::array<uint8_t, 12> readback{};
        if (!aspem_machine_peek(machine_.get(), 0, readback.data(), readback.size()) ||
            readback != program)
            return false;
        const auto home = aspem::key_code("home");
        const auto del = aspem::key_code("del");
        if (!key_buttons_[home] || !key_buttons_[del] ||
            !key_buttons_[del]->toolTip().contains("Delete"))
            return false;
        setFocus();
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Home, Qt::NoModifier);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_Home, Qt::NoModifier);
        keyPressEvent(&press);
        if (!controls_->key_pressed(home) || !key_buttons_[home]->guest_pressed())
            return false;
        input(home, true, true);
        keyReleaseEvent(&release);
        if (!controls_->key_pressed(home) || !key_buttons_[home]->guest_pressed())
            return false;
        release_keys();
        if (controls_->key_pressed(home) || key_buttons_[home]->guest_pressed())
            return false;
        QKeyEvent del_press(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        QKeyEvent del_release(QEvent::KeyRelease, Qt::Key_Delete, Qt::NoModifier);
        keyPressEvent(&del_press);
        if (!controls_->key_pressed(del) || !key_buttons_[del]->guest_pressed())
            return false;
        debug_dock_->show();
        address_->setFocus();
        QApplication::processEvents();
        if (!is_editor(focusWidget()) || controls_->key_pressed(del) ||
            key_buttons_[del]->guest_pressed())
            return false;
        keyPressEvent(&del_press);
        if (controls_->key_pressed(del))
            return false;
        keyReleaseEvent(&del_release);
        debug_dock_->hide();
        setFocus();
        usb_->trigger();
        if (!controls_->usb_connected())
            return false;
        restart_->trigger();
        if (controls_->usb_connected() || !controls_->breakpoints().empty() ||
            controls_->generation() != 1)
            return false;
        checkpoint_create_->trigger();
        const auto saved = controls_->checkpoints();
        if (saved.size() != 1 || saved[0].elapsed_slots != aspem_machine_slots(machine_.get()))
            return false;
        step_->trigger();
        refresh_checkpoints();
        if (checkpoint_restore_->actions().size() != 1)
            return false;
        checkpoint_restore_->actions().front()->trigger();
        if (aspem_machine_slots(machine_.get()) != saved[0].elapsed_slots ||
            controls_->generation() != 2)
            return false;
        checkpoint_drop_->actions().front()->trigger();
        if (!controls_->checkpoints().empty())
            return false;
        const auto portable = host_path(temporary.filePath("desktop.aspstate"));
        const auto shift = aspem::key_code("shift");
        controls_->key(shift, true);
        controls_->set_usb(true);
        const auto portable_slots = aspem_machine_slots(machine_.get());
        controls_->save_portable(*boot_, portable);
        controls_->key(shift, false);
        controls_->set_usb(false);
        step_->trigger();
        restore_portable(portable);
        refresh();
        if (aspem_machine_slots(machine_.get()) != portable_slots || controls_->generation() != 3)
            return false;
        if (!controls_->key_pressed(shift) || !key_buttons_[shift]->guest_pressed())
            return false;
        if (!usb_->isChecked() || !controls_->usb_connected() || timer_.isActive())
            return false;
        release_keys_->trigger();
        if (controls_->key_pressed(shift) || key_buttons_[shift]->guest_pressed())
            return false;
        usb_->trigger();
        const auto before = aspem_machine_slots(machine_.get());
        developer_layout_->trigger();
        auto child = fork_window();
        if (!child->developer_layout_->isChecked() ||
            child->dockWidgetArea(child->debug_dock_) != Qt::RightDockWidgetArea ||
            aspem_machine_slots(machine_.get()) != before)
            return false;
        child->calculator_layout_->trigger();
        if (!developer_layout_->isChecked() || debug_dock_->isHidden())
            return false;
        if (aspem_machine_slots(child->machine_.get()) != before || child->timer_.isActive())
            return false;
        child->step_->trigger();
        child->controls_->set_usb(true);
        if (aspem_machine_slots(child->machine_.get()) != before + 1 ||
            aspem_machine_slots(machine_.get()) != before || controls_->usb_connected())
            return false;
        child->restart_->trigger();
        if (aspem_machine_slots(child->machine_.get()) != 0 || child->controls_->usb_connected())
            return false;
        child.reset();
        inspect_code();
        if (!code_->toPlainText().contains("mov r0, #0x7"))
            return false;
        refresh();
        if (aspem_machine_slots(machine_.get()) != before ||
            lcd_->image().size() != QSize(256, 128))
            return false;
        options.image = host_path(temporary.filePath("watch.bin"));
        const std::array<uint8_t, 20> watch_program{0x80, 0,    0xa0, 0xe3, 0x2a, 0x10, 0xa0,
                                                    0xe3, 0,    0x10, 0x80, 0xe5, 0,    0x20,
                                                    0x90, 0xe5, 0xfe, 0xff, 0xff, 0xea};
        {
            std::ofstream file(options.image, std::ios::binary);
            file.write(reinterpret_cast<const char*>(watch_program.data()), watch_program.size());
        }
        load(options, false);
        trace_mode_->setCurrentIndex(3);
        trace_dock_->show();
        trace_start_->click();
        controls_->change_watchpoint({0x81, 1, 2, true}, true);
        const auto watched = controls_->run(100, true);
        if (!watched.hit || !watched.watch.hit || watched.used != 3 || watched.watch.pc != 8 ||
            watched.watch.physical_address != 0x80 || watched.watch.value != 42 ||
            !watched.watch.write)
            return false;
        debug_dock_->show();
        refresh();
        if (!registers_->toPlainText().contains("Watch hit: Write") ||
            !statusBar()->currentMessage().contains(ui("Watchpoint")))
            return false;
        if (!trace_text_->toPlainText().contains("W32  VA=0x00000080") ||
            controls_->trace_info().count != 1)
            return false;
        trace_stop_->click();
        const auto stopped_at = aspem_machine_slots(machine_.get());
        follow_data_->click();
        if (memory_->textCursor().selectedText() != "2a" || address_->text() != "0x00000080")
            return false;
        follow_code_->click();
        if (code_address_->text() != "0x00000008" || code_mode_->currentIndex() != 1 ||
            !code_->toPlainText().contains("0xe5801000") ||
            aspem_machine_slots(machine_.get()) != stopped_at)
            return false;
        trace_dock_->raise();
        auto watched_child = fork_window();
        if (watched_child->controls_->watchpoints().size() != 1 ||
            watched_child->controls_->last_watch_hit().hit)
            return false;
        watched_child->controls_->clear_watchpoints();
        if (controls_->watchpoints().size() != 1)
            return false;
        controls_->trace_start(8);
        controls_->run(3, false);
        trace_dock_->show();
        refresh();
        if (!trace_text_->toPlainText().contains("0xe5902000") ||
            !trace_label_->text().contains("3/8") || watched_child->controls_->trace_info().active)
            return false;
        controls_->trace_stop();
        if (controls_->trace_info().count != 3)
            return false;
        watched_child.reset();
        options.image = host_path(temporary.filePath("exception.bin"));
        const std::array<uint8_t, 12> exception_program{0x12, 0, 0,    0xef, 0,    0,
                                                        0,    0, 0xfe, 0xff, 0xff, 0xea};
        {
            std::ofstream file(options.image, std::ios::binary);
            file.write(reinterpret_cast<const char*>(exception_program.data()),
                       exception_program.size());
        }
        load(options, false);
        trace_dock_->show();
        trace_mode_->setCurrentIndex(1);
        trace_start_->click();
        step_->trigger();
        refresh();
        if (!trace_text_->toPlainText().contains("[svc]") || trace_mode_->isEnabled() ||
            controls_->trace_info().count != 1)
            return false;
        trace_stop_->click();
        if (!trace_mode_->isEnabled())
            return false;
        debug_dock_->show();
        system_tabs_->setCurrentIndex(1);
        const auto inspected_slots = aspem_machine_slots(machine_.get());
        refresh_system();
        if (!inspector_text_->toPlainText().contains("SCTLR") ||
            !inspector_text_->toPlainText().contains("SVC") || inspector_target_->count() != 28)
            return false;
        inspector_target_->setCurrentIndex(
            inspector_target_->findData(QVariant::fromValue(0x80080000u)));
        refresh_system();
        if (!inspector_text_->toPlainText().contains("CLOCK_GATED"))
            return false;
        translate_address_->setText("0x80080000");
        inspect_translation();
        if (!translation_text_->text().contains("PA 0x80080000") ||
            aspem_machine_slots(machine_.get()) != inspected_slots)
            return false;
        system_tabs_->setCurrentIndex(0);
        return true;
    }

  protected:
    void keyPressEvent(QKeyEvent* event) override {
        if (is_editor(focusWidget()) ||
            (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier))) {
            QMainWindow::keyPressEvent(event);
            return;
        }
        if (auto code = lookup(event->key())) {
            if (!event->isAutoRepeat())
                input(*code, true, false);
            event->accept();
        } else {
            QMainWindow::keyPressEvent(event);
        }
    }
    void keyReleaseEvent(QKeyEvent* event) override {
        if (auto code = lookup(event->key()); code && host_keys_[*code]) {
            if (!event->isAutoRepeat())
                input(*code, false, false);
            event->accept();
        } else {
            QMainWindow::keyReleaseEvent(event);
        }
    }
    bool event(QEvent* event) override {
        if (event->type() == QEvent::WindowDeactivate && !typing_)
            release_keys();
        return QMainWindow::event(event);
    }
    void closeEvent(QCloseEvent* event) override {
        if (!confirm_replace()) {
            event->ignore();
            return;
        }
        pause();
        release_keys();
        if (persist_layout_) {
            QSettings settings;
            save_window_settings(settings);
            save_recent(settings);
        }
        QMainWindow::closeEvent(event);
    }

  private:
    static bool is_editor(const QWidget* widget) {
        for (auto* w = widget; w; w = w->parentWidget()) {
            if (qobject_cast<const QLineEdit*>(w) || qobject_cast<const QPlainTextEdit*>(w) ||
                qobject_cast<const QComboBox*>(w))
                return true;
            if (w->isWindow())
                break;
        }
        return false;
    }
    static std::optional<unsigned> lookup(int host) {
        if (host == Qt::Key_Enter)
            host = Qt::Key_Return;
        if (host == Qt::Key_Delete)
            host = Qt::Key_Backspace;
        for (const auto& k : softkeys)
            if (k.shortcut == host)
                return aspem::key_code(k.id);
        for (const auto& k : keypad)
            if (k.shortcut && k.shortcut == host)
                return aspem::key_code(k.id);
        return std::nullopt;
    }
    void button(const Key& k, int index) {
        auto* item = new CalculatorKey(face_, QString::fromUtf8(k.name), index);
        item->setFocusPolicy(Qt::NoFocus);
        face_->keys[size_t(index)] = item;
        const auto code = aspem::key_code(k.id);
        key_buttons_[code] = item;
        item->setAccessibleName(QString::fromUtf8(k.name));
        if (k.shortcut) {
            QString shortcut = QKeySequence(k.shortcut).toString(QKeySequence::NativeText);
            if (k.shortcut == Qt::Key_Backspace)
                shortcut += " / Delete";
            if (k.shortcut == Qt::Key_Return)
                shortcut += " / Enter";
            item->setToolTip(QString::fromUtf8(k.name) + " — " + shortcut);
        }
        connect(item, &QPushButton::pressed, this, [this, code] { input(code, true, true); });
        connect(item, &QPushButton::released, this, [this, code] { input(code, false, true); });
    }
    void input(unsigned code, bool pressed, bool mouse) {
        if (!controls_ || !controls_->fault().empty())
            return;
        auto& source = mouse ? mouse_keys_ : host_keys_;
        source[code] = pressed;
        guarded([&] { controls_->key(code, mouse_keys_[code] || host_keys_[code]); });
    }
    void release_host_keys() {
        if (std::none_of(host_keys_.begin(), host_keys_.end(), [](bool held) { return held; }))
            return;
        if (!controls_ || !controls_->fault().empty()) {
            host_keys_.fill(false);
            return;
        }
        guarded([&] {
            for (unsigned code = 0; code < host_keys_.size(); ++code) {
                if (!host_keys_[code])
                    continue;
                host_keys_[code] = false;
                controls_->key(code, mouse_keys_[code]);
            }
        });
    }
    void release_keys() {
        host_keys_.fill(false);
        mouse_keys_.fill(false);
        if (controls_ && controls_->fault().empty())
            guarded([&] { controls_->release_all(); });
    }
    void pause() {
        timer_.stop();
        refresh();
    }
    template <typename Function> void guarded(Function function) {
        try {
            function();
        } catch (const std::exception& error) {
            timer_.stop();
            statusBar()->showMessage(QString::fromUtf8(error.what()));
            if (!controls_ || controls_->fault().empty())
                QMessageBox::warning(this, ui("Operation failed"), QString::fromUtf8(error.what()));
        }
        refresh();
    }
    bool confirm_replace() {
        return !pending_import_ ||
               QMessageBox::question(this, ui("Program imported"),
                                     ui("An imported Program is only in this session. Continue "
                                        "without saving a machine state?"),
                                     QMessageBox::Yes | QMessageBox::Cancel,
                                     QMessageBox::Cancel) == QMessageBox::Yes;
    }
    void build_programs() {
        program_dock_ = new QDockWidget(ui("HP Programs"), this);
        program_dock_->setObjectName("HPPrograms");
        auto* page = new QWidget(program_dock_);
        auto* column = new QVBoxLayout(page);
        auto row = [column] {
            auto* h = new QHBoxLayout;
            column->addLayout(h);
            return h;
        };
        auto button = [page](QHBoxLayout* bar, const QString& label, auto f) {
            auto* b = new QPushButton(label, page);
            bar->addWidget(b);
            connect(b, &QPushButton::clicked, page, f);
        };
        auto* files = row();
        button(files, ui("Calculator objects"), [this] { storage_->trigger(); });
        button(files, ui("New Program..."), [this] { new_program_->trigger(); });
        auto* hints = new QLabel(
            ui("Start on an empty HOME line. Run and Debug call a zero-argument function."), page);
        hints->setWordWrap(true);
        column->addWidget(hints);
        auto* invoke = row();
        program_name_ = new QLineEdit(page);
        program_name_->setPlaceholderText(ui("Function name"));
        program_name_->setValidator(new QRegularExpressionValidator(
            QRegularExpression("[A-Za-z][A-Za-z0-9]{0,7}"), program_name_));
        invoke->addWidget(program_name_);
        button(invoke, ui("Run"), [this] { send_home("run", program_name_->text()); });
        button(invoke, ui("Debug"), [this] { send_home("debug", program_name_->text()); });
        auto* find = new QLineEdit(page);
        find->setPlaceholderText(ui("Find in source"));
        column->addWidget(find);
        source_view_ = new QPlainTextEdit(page);
        source_view_->setReadOnly(true);
        source_view_->setLineWrapMode(QPlainTextEdit::NoWrap);
        source_view_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        source_view_->setPlaceholderText(
            ui("Open a Program in Calculator objects to pin its source here."));
        column->addWidget(source_view_, 1);
        connect(find, &QLineEdit::returnPressed, page, [this, find] {
            if (!find->text().isEmpty() && !source_view_->find(find->text())) {
                source_view_->moveCursor(QTextCursor::Start);
                source_view_->find(find->text());
            }
        });
        call_stack_ = new QLabel(page);
        call_stack_->setWordWrap(true);
        call_stack_->setTextFormat(Qt::PlainText);
        column->addWidget(call_stack_);
        auto* target = row();
        auto* statement = new QSpinBox(page);
        statement->setRange(1, 32767);
        statement->setPrefix(ui("Statement "));
        target->addWidget(statement);
        button(target, ui("Run to statement"),
               [this, statement] { send_home("step", {}, {}, unsigned(statement->value())); });
        column->addWidget(new QLabel(ui("Guest debugger • Rev 17818"), page));
        auto* steps = row();
        button(steps, ui("F1 Over"), [this] { send_home("over"); });
        button(steps, ui("F2 Step"), [this] { send_home("step"); });
        button(steps, ui("F4 Stop"), [this] { send_home("stop"); });
        auto* context = row();
        button(context, ui("F3 Variables"), [this] { send_home("variables"); });
        button(context, ui("F5 Contents"), [this] { send_home("contents"); });
        column->addWidget(new QLabel(ui("HOME variables"), page));
        auto* variables = row();
        auto* symbol = new QComboBox(page);
        for (char ch = 'A'; ch <= 'Z'; ++ch)
            symbol->addItem(QString(QChar::fromLatin1(ch)));
        variables->addWidget(symbol);
        auto* value = new QLineEdit(page);
        value->setPlaceholderText(ui("Integer"));
        value->setValidator(
            new QRegularExpressionValidator(QRegularExpression("-?[0-9]{1,12}"), value));
        variables->addWidget(value);
        button(variables, ui("Store"),
               [this, symbol, value] { send_home("store", symbol->currentText(), value->text()); });
        button(variables, ui("Recall"),
               [this, symbol] { send_home("recall", symbol->currentText()); });
        variables_dock_ = new QDockWidget(ui("System variables"), this);
        variables_dock_->setObjectName("SystemVariables");
        variables_ = new QTableWidget(0, 4, variables_dock_);
        variables_->setHorizontalHeaderLabels(
            {ui("Name"), ui("Scope"), ui("Value"), ui("Address")});
        variables_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        variables_->setSelectionBehavior(QAbstractItemView::SelectRows);
        variables_->setSelectionMode(QAbstractItemView::SingleSelection);
        variables_->verticalHeader()->hide();
        variables_->verticalHeader()->setDefaultSectionSize(23);
        variables_->setAlternatingRowColors(true);
        variables_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        variables_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        variables_->setMinimumWidth(272);
        variables_dock_->setWidget(variables_);
        addDockWidget(Qt::RightDockWidgetArea, variables_dock_);
        variables_dock_->hide();
        connect(variables_, &QTableWidget::cellDoubleClicked, this,
                [this, symbol, value](int row, int col) {
                    if (col == 3) {
                        const auto target = variables_->item(row, 3)->text();
                        if (!target.startsWith("0x"))
                            return;
                        pause();
                        address_->setText(target);
                        debug_dock_->show();
                        debug_dock_->raise();
                        refresh();
                        return;
                    }
                    if (variables_->item(row, 1)->text() != "HOME")
                        return;
                    const auto i = symbol->findText(variables_->item(row, 0)->text());
                    if (i < 0)
                        return;
                    symbol->setCurrentIndex(i);
                    program_dock_->show();
                    program_dock_->raise();
                    value->setText(variables_->item(row, 2)->text());
                    if (!value->hasAcceptableInput())
                        value->clear();
                    value->setFocus();
                    value->selectAll();
                });
        for (auto* dock : {program_dock_, variables_dock_})
            connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
                if (visible && controls_)
                    refresh_hp();
            });
        program_dock_->setWidget(page);
        addDockWidget(Qt::RightDockWidgetArea, program_dock_);
        program_dock_->hide();
    }
    void refresh_hp() {
        const auto view = boot_ && boot_->options().kind == aspem::ImageKind::Nand
                              ? aspem::hp::inspect(machine_.get())
                              : aspem::hp::View{};
        QStringList frames;
        int row = 0;
        auto add = [&](const aspem::hp::Value& entry, const QString& scope) {
            if (row >= variables_->rowCount())
                variables_->insertRow(row);
            const QStringList cells{
                QString::fromStdString(entry.name), scope, QString::fromStdString(entry.text),
                entry.address ? QStringLiteral("0x%1").arg(entry.address, 8, 16, QChar('0'))
                              : QStringLiteral("—")};
            for (int col = 0; col < 4; ++col) {
                auto* cell = variables_->item(row, col);
                if (!cell) {
                    cell = new QTableWidgetItem;
                    variables_->setItem(row, col, cell);
                }
                if (cell->text() != cells[col])
                    cell->setText(cells[col]);
            }
            ++row;
        };
        for (const auto& frame : view.frames) {
            const auto scope = QString::fromStdString(frame.function);
            frames << ui("%1 • statement %2").arg(scope).arg(frame.statement);
            for (const auto& local : frame.locals)
                add(local, scope);
        }
        for (const auto& global : view.globals)
            add(global, QStringLiteral("HOME"));
        variables_->setRowCount(row);
        call_stack_->setText(frames.isEmpty() ? ui("Debugger idle")
                                              : frames.join(QStringLiteral("  →  ")));
        QList<QTextEdit::ExtraSelection> marks;
        if (!view.frames.empty()) {
            const auto& current = view.frames.back();
            const auto name = QString::fromStdString(current.function);
            if (!view.source.empty() &&
                (program_name_->text() != name || source_view_->toPlainText().isEmpty())) {
                try {
                    pin_program(name, view.source);
                } catch (const std::invalid_argument&) {
                    // A stale or incomplete cached string cannot replace pinned source.
                }
            }
            // Only correlate straight-line, single-statement source. For blocks,
            // the firmware ordinal, not a guessed text line, remains visible.
            if (program_name_->text() == name && !source_view_->toPlainText().isEmpty()) {
                auto* doc = source_view_->document();
                QList<QTextBlock> statements;
                bool body = false;
                for (auto block = doc->begin(); block.isValid(); block = block.next()) {
                    const auto text = block.text().trimmed();
                    if (text.isEmpty() || text.startsWith("//"))
                        continue;
                    if (!body) {
                        body = text == "BEGIN";
                        continue;
                    }
                    if (text == "END;")
                        break;
                    if (text.count(';') != 1 || !text.endsWith(';') || text.contains('"') ||
                        text.startsWith("IF ") || text.startsWith("FOR ") ||
                        text.startsWith("WHILE ")) {
                        statements.clear();
                        break;
                    }
                    statements.append(block);
                }
                if (current.statement && current.statement <= unsigned(statements.size())) {
                    QTextEdit::ExtraSelection marker;
                    marker.format.setBackground(palette().highlight());
                    marker.format.setForeground(palette().highlightedText());
                    marker.format.setProperty(QTextFormat::FullWidthSelection, true);
                    marker.cursor = QTextCursor(statements.at(current.statement - 1));
                    marks.append(marker);
                    if (last_statement_ != current.statement) {
                        source_view_->setTextCursor(marker.cursor);
                        source_view_->ensureCursorVisible();
                    }
                }
            }
            last_statement_ = current.statement;
        } else {
            last_statement_ = 0;
        }
        source_view_->setExtraSelections(marks);
    }
    void pin_program(const QString& name, const std::vector<uint8_t>& source) {
        source_view_->setPlainText(aspem::desktop::decode_source(source));
        program_name_->setText(name);
    }
    void send_home(std::string_view action, const QString& name = {}, const QString& value = {},
                   unsigned until = 0) {
        if (!controls_ || !boot_ || boot_->options().kind != aspem::ImageKind::Nand)
            return;
        const bool resume = timer_.isActive();
        pause();
        guarded([&] {
            const auto keys =
                controls_->home_keys(action, name.toUpper().toStdString(), value.toStdString());
            std::string origin;
            if (until) {
                const auto start = aspem::hp::inspect(machine_.get());
                if (start.frames.empty())
                    throw std::invalid_argument("Start the stock debugger first");
                if (start.frames.back().statement == until)
                    return;
                origin = start.frames.back().function;
            }
            unsigned steps = 0;
            // Split each key into time slices. The dialog keeps other guest
            // commands out while the user can cancel even during a long tap.
            QDialog progress(this);
            progress.setWindowTitle(ui("Calculator input"));
            auto* box = new QVBoxLayout(&progress);
            auto* key = new QLabel(&progress);
            auto* bar = new QProgressBar(&progress);
            auto* cancel = new QDialogButtonBox(QDialogButtonBox::Cancel, &progress);
            box->addWidget(key);
            box->addWidget(bar);
            box->addWidget(cancel);
            bar->setRange(0, int(keys.size()) * 2);
            connect(cancel, &QDialogButtonBox::rejected, &progress, &QDialog::reject);
            QTimer pump;
            size_t phase = 0;
            uint64_t remaining = 0;
            std::optional<unsigned> down;
            std::exception_ptr error;
            connect(&pump, &QTimer::timeout, &progress, [&] {
                try {
                    if (!remaining) {
                        const auto label = keys[phase / 2];
                        const auto code = aspem::key_code(label);
                        if (phase % 2 == 0) {
                            key->setText(
                                QStringLiteral("%1 / %2   %3")
                                    .arg(phase / 2 + 1)
                                    .arg(keys.size())
                                    .arg(QString::fromUtf8(label.data(), qsizetype(label.size()))));
                            controls_->key(code, true);
                            down = code;
                            remaining = aspem::SessionControls::home_hold;
                        } else {
                            controls_->key(code, false);
                            down.reset();
                            remaining = aspem::SessionControls::home_settle;
                            if (phase + 1 == 2 * keys.size())
                                remaining += 25000000;
                        }
                        refresh();
                    }
                    const auto chunk = std::min<uint64_t>(remaining, 500000);
                    if (controls_->run(chunk, true).hit) {
                        progress.reject();
                        return;
                    }
                    remaining -= chunk;
                    if (!remaining) {
                        ++phase;
                        bar->setValue(int(phase));
                        if (phase == 2 * keys.size()) {
                            if (until && ++steps < 128) {
                                const auto current = aspem::hp::inspect(machine_.get());
                                if (!current.frames.empty() &&
                                    current.frames.back().function == origin &&
                                    current.frames.back().statement != until) {
                                    phase = 0;
                                    progress.setWindowTitle(
                                        ui("%1 • statement %2")
                                            .arg(QString::fromStdString(origin))
                                            .arg(current.frames.back().statement));
                                    return;
                                }
                            }
                            progress.accept();
                        }
                    }
                } catch (...) {
                    error = std::current_exception();
                    progress.reject();
                }
            });
            // A modal dialog deactivates the parent. The input plan owns
            // synthetic keys until release, cancellation or a CPU stop.
            QScopedValueRollback<bool> typing(typing_, true);
            pump.start(0);
            const auto accepted = progress.exec() == QDialog::Accepted;
            pump.stop();
            if (down && controls_->fault().empty())
                controls_->key(*down, false);
            if (error)
                std::rethrow_exception(error);
            if (resume && accepted && !until)
                timer_.start();
        });
        setFocus();
    }
    void import_program(const std::string& name, const std::vector<uint8_t>& source) {
        controls_->import_stock_program(name, source);
        pending_import_ = true;
        pin_program(QString::fromStdString(name), source);
    }
    bool edit_program(QWidget* parent, std::vector<uint8_t> bytes) {
        aspem::desktop::ProgramEditor editor(
            parent, std::move(bytes),
            [this](const std::string& name, const auto& source) { import_program(name, source); });
        if (editor.exec() != QDialog::Accepted)
            return false;
        QMessageBox::information(parent, ui("Program imported"),
                                 ui("Verified by readback. Use Shift → ON/C to save guest data "
                                    "before cold restart or NAND export."));
        return true;
    }
    void browse_stock() {
        const auto objects = controls_->stock_objects();
        QDialog dialog(this);
        dialog.setWindowTitle(ui("Calculator objects"));
        auto* layout = new QVBoxLayout(&dialog);
        auto* description = new QLabel(
            ui("%1 objects • Select a Program to view or copy its source").arg(objects.size()),
            &dialog);
        description->setTextFormat(Qt::PlainText);
        description->setWordWrap(true);
        layout->addWidget(description);
        auto* filter = new QLineEdit(&dialog);
        filter->setPlaceholderText(ui("Filter by name, type or index"));
        layout->addWidget(filter);
        auto* list = new QListWidget(&dialog);
        connect(filter, &QLineEdit::textChanged, &dialog, [list](const QString& text) {
            list->setCurrentRow(-1);
            for (int row = 0; row < list->count(); ++row)
                list->item(row)->setHidden(
                    !list->item(row)->text().contains(text, Qt::CaseInsensitive));
        });
        for (const auto& item : objects) {
            // Assemble code units explicitly; do not cast unaligned guest bytes.
            QString name;
            for (size_t i = 0; i < item.name.size(); i += 2)
                name += QChar(ushort(item.name[i] | (unsigned(item.name[i + 1]) << 8)));
            const auto type = item.kind == 6 ? QStringLiteral("Program")
                                             : QStringLiteral("Type %1").arg(item.kind);
            list->addItem(QStringLiteral("%1 • %2 • #%3")
                              .arg(type, name.isEmpty() ? QStringLiteral("(unnamed)") : name)
                              .arg(item.index));
        }
        layout->addWidget(list, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        auto* raw = buttons->addButton(ui("Export object..."), QDialogButtonBox::ActionRole);
        raw->setEnabled(false);
        connect(list, &QListWidget::currentRowChanged, &dialog,
                [raw](int i) { raw->setEnabled(i >= 0); });
        connect(raw, &QPushButton::clicked, &dialog, [&] {
            const auto i = list->currentRow();
            if (i < 0 || size_t(i) >= objects.size())
                return;
            const auto path =
                QFileDialog::getSaveFileName(&dialog, ui("Export object..."), {}, "Binary (*.bin)");
            if (path.isEmpty())
                return;
            try {
                aspem::write_new_file(host_path(path),
                                      controls_->stock_object(objects[size_t(i)].key()));
            } catch (const std::exception& e) {
                QMessageBox::warning(&dialog, ui("Operation failed"), QString::fromUtf8(e.what()));
            }
        });
        auto* export_program =
            buttons->addButton(ui("Export Program source..."), QDialogButtonBox::ActionRole);
        auto* edit = buttons->addButton(ui("Open source..."), QDialogButtonBox::ActionRole);
        edit->setEnabled(false);
        connect(edit, &QPushButton::clicked, &dialog, [&] {
            int row = list->currentRow();
            if (row < 0 || size_t(row) >= objects.size() || objects[size_t(row)].kind != 6)
                return;
            try {
                const auto& obj = objects[size_t(row)];
                auto bytes = controls_->stock_program(obj.key());
                pin_program(aspem::desktop::decode_source(obj.name), bytes);
                if (edit_program(&dialog, std::move(bytes)))
                    dialog.accept();
            } catch (const std::exception& e) {
                QMessageBox::warning(&dialog, "Read failed", QString::fromUtf8(e.what()));
            }
        });
        connect(list, &QListWidget::itemActivated, &dialog, [edit] { edit->click(); });
        export_program->setEnabled(false);
        connect(list, &QListWidget::currentRowChanged, &dialog, [&, export_program](int row) {
            export_program->setEnabled(row >= 0 && size_t(row) < objects.size() &&
                                       objects[size_t(row)].kind == 6);
            edit->setEnabled(export_program->isEnabled());
        });
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(export_program, &QPushButton::clicked, &dialog, [&] {
            const auto row = list->currentRow();
            if (row < 0 || size_t(row) >= objects.size() || objects[size_t(row)].kind != 6)
                return;
            const auto path = QFileDialog::getSaveFileName(
                &dialog, "Export Program source (UTF-16LE)", {}, "Text file (*.txt)");
            if (path.isEmpty())
                return;
            try {
                const auto bytes = controls_->stock_program(objects[size_t(row)].key());
                aspem::write_new_file(host_path(path), bytes);
                description->setText(
                    QStringLiteral("Exported %1 source bytes to a new file.").arg(bytes.size()));
            } catch (const std::exception& error) {
                QMessageBox::warning(&dialog, "Export failed", QString::fromUtf8(error.what()));
            }
        });
        layout->addWidget(buttons);
        dialog.resize(550, 480);
        dialog.exec();
    }
    static constexpr qsizetype max_recent = 8;
    static QVariantMap recent_record(const aspem::LaunchOptions& options) {
        const auto absolute = [](const std::filesystem::path& path) {
            return path.empty() ? QString{} : QFileInfo(show_path(path)).absoluteFilePath();
        };
        return {{"kind", static_cast<int>(options.kind)},
                {"image", absolute(options.image)},
                {"ocrom", absolute(options.ocrom)},
                {"nand", absolute(options.nand)},
                {"profile", QString::fromStdString(options.profile)},
                {"format", QString::fromStdString(options.nand_format)},
                {"chip", options.chip_id},
                {"entry", options.entry}};
    }
    static std::optional<aspem::LaunchOptions> recent_options(const QVariantMap& record) {
        bool kind_ok = false, chip_ok = false, entry_ok = false;
        const auto kind = record.value("kind").toInt(&kind_ok);
        const auto chip = record.value("chip").toUInt(&chip_ok);
        const auto entry = record.value("entry").toUInt(&entry_ok);
        const auto image = record.value("image").toString();
        const auto profile = record.value("profile").toString();
        const auto format = record.value("format").toString();
        if (!kind_ok || !chip_ok || !entry_ok || kind < static_cast<int>(aspem::ImageKind::Sram) ||
            kind > static_cast<int>(aspem::ImageKind::Nand) || image.isEmpty() ||
            !QFileInfo(image).isAbsolute() ||
            (profile != "legacy" && profile != "k9f1g08u0d-cs0" && profile != "h27u1g8f2b-cs0") ||
            (format != "normalized" && format != "stmp3770-ecc4"))
            return std::nullopt;
        aspem::LaunchOptions result;
        result.kind = static_cast<aspem::ImageKind>(kind);
        result.image = host_path(image);
        result.ocrom = host_path(record.value("ocrom").toString());
        result.nand = host_path(record.value("nand").toString());
        result.profile = profile.toStdString();
        result.nand_format = format.toStdString();
        result.chip_id = chip;
        result.entry = entry;
        return result;
    }
    void refresh_recent_menu() {
        recent_menu_->clear();
        for (const auto& value : recent_) {
            const auto options = recent_options(value.toMap());
            if (!options)
                continue;
            auto* action = recent_menu_->addAction(QFileInfo(show_path(options->image)).fileName());
            action->setToolTip(show_path(options->image));
            connect(action, &QAction::triggered, this, [this, options = *options] {
                pause();
                release_keys();
                guarded([&] { load(options, true); });
            });
        }
        if (!recent_.empty())
            recent_menu_->addSeparator();
        auto* clear = recent_menu_->addAction(ui("Clear recent"));
        clear->setEnabled(!recent_.empty());
        connect(clear, &QAction::triggered, this, [this] {
            recent_.clear();
            refresh_recent_menu();
            if (persist_layout_) {
                QSettings settings;
                save_recent(settings);
            }
        });
        recent_menu_->setToolTipsVisible(true);
    }
    void restore_recent(QSettings& settings) {
        recent_.clear();
        for (const auto& value : settings.value("recent/calculators").toList()) {
            if (recent_.size() >= max_recent)
                break;
            if (recent_options(value.toMap()) && !recent_.contains(value))
                recent_.append(value);
        }
        refresh_recent_menu();
    }
    void save_recent(QSettings& settings) const {
        settings.setValue("recent/calculators", recent_);
        settings.sync();
    }
    void remember_calculator(const aspem::LaunchOptions& options) {
        const QVariant record(recent_record(options));
        recent_.removeAll(record);
        recent_.prepend(record);
        while (recent_.size() > max_recent)
            recent_.removeLast();
        refresh_recent_menu();
        if (persist_layout_) {
            QSettings settings;
            save_recent(settings);
        }
    }
    void open_window(const aspem::LaunchOptions* options) {
        if (instances_.size() >= 3)
            throw std::runtime_error("At most three calculator windows");
        auto child = std::make_unique<Window>();
        child->recent_ = recent_;
        child->refresh_recent_menu();
        child->set_colors(lcd_->ink, lcd_->paper);
        if (options)
            child->load(*options, true);
        child->setAttribute(Qt::WA_DeleteOnClose);
        child->show();
        child.release();
    }
    void show_library() {
        QSettings settings;
        auto records = settings.value("library/records").toList();
        QDialog dialog(this);
        dialog.setWindowTitle(ui("Calculator library"));
        dialog.resize(620, 400);
        auto* layout = new QVBoxLayout(&dialog);
        auto* search = new QLineEdit(&dialog);
        search->setPlaceholderText(ui("Search calculators and paths"));
        auto* list = new QListWidget(&dialog);
        auto* details = new QLabel(&dialog);
        details->setTextFormat(Qt::PlainText);
        details->setWordWrap(true);
        layout->addWidget(search);
        layout->addWidget(list, 1);
        layout->addWidget(details);
        auto* row = new QHBoxLayout;
        auto* pin = new QPushButton(ui("Add current..."), &dialog);
        pin->setEnabled(bool(boot_));
        auto* remove = new QPushButton(ui("Forget"), &dialog);
        auto* open =
            new QPushButton(boot_ ? ui("Open in new window") : ui("Open calculator..."), &dialog);
        row->addWidget(pin);
        row->addWidget(remove);
        row->addStretch();
        row->addWidget(open);
        layout->addLayout(row);
        auto updateList = [&] {
            list->clear();
            for (qsizetype i = 0; i < records.size(); ++i) {
                const auto record = records[i].toMap();
                auto option = recent_options(record);
                if (!option)
                    continue;
                const auto label =
                    record.value("name").toString() + "    •    " + show_path(option->image);
                if (!label.contains(search->text(), Qt::CaseInsensitive))
                    continue;
                auto* item = new QListWidgetItem(label, list);
                item->setData(Qt::UserRole, i);
            }
            list->setCurrentRow(0);
            if (!list->count()) {
                open->setEnabled(false);
                remove->setEnabled(false);
                details->setText(
                    ui("No matches. Add an open calculator to keep its launch settings here."));
            }
        };
        connect(list, &QListWidget::currentItemChanged, &dialog, [&](QListWidgetItem* item) {
            if (!item)
                return;
            const auto record = records.at(item->data(Qt::UserRole).toInt()).toMap();
            auto option = recent_options(record);
            if (!option)
                return;
            QString text = QString::fromStdString(option->profile + " / " + option->nand_format) +
                           "    " + hex32(option->chip_id);
            bool ready = true;
            for (const auto* path : {&option->image, &option->ocrom, &option->nand}) {
                if (path->empty())
                    continue;
                QFileInfo file(show_path(*path));
                const bool valid = file.isFile() && file.isReadable();
                ready &= valid;
                text += "\n" + (valid ? QString{} : QStringLiteral("Missing • ")) + file.filePath();
            }
            details->setText(text);
            open->setEnabled(ready && instances_.size() < 3);
            remove->setEnabled(true);
        });
        connect(search, &QLineEdit::textChanged, &dialog, updateList);
        connect(pin, &QPushButton::clicked, &dialog, [&] {
            if (!boot_)
                return;
            QString name = QInputDialog::getText(
                               &dialog, ui("Add calculator"), ui("Name"), QLineEdit::Normal,
                               QFileInfo(show_path(boot_->options().image)).completeBaseName())
                               .trimmed();
            if (name.isEmpty())
                return;
            for (const auto& entry : records) {
                if (entry.toMap().value("name").toString().compare(name, Qt::CaseInsensitive) ==
                    0) {
                    details->setText(ui("That name is already in use."));
                    return;
                }
            }
            auto record = recent_record(boot_->options());
            record.insert("name", name);
            records.prepend(record);
            settings.setValue("library/records", records);
            search->clear();
            updateList();
        });
        connect(remove, &QPushButton::clicked, &dialog, [&] {
            if (!list->currentItem())
                return;
            records.removeAt(list->currentItem()->data(Qt::UserRole).toInt());
            settings.setValue("library/records", records);
            updateList();
        });
        connect(list, &QListWidget::itemActivated, &dialog, [open] { open->click(); });
        connect(open, &QPushButton::clicked, &dialog, [&] {
            if (!list->currentItem())
                return;
            auto option =
                recent_options(records.at(list->currentItem()->data(Qt::UserRole).toInt()).toMap());
            if (!option)
                return;
            try {
                if (!boot_)
                    load(*option, true);
                else
                    open_window(&*option);
                dialog.accept();
            } catch (const std::exception& e) {
                details->setText(QString::fromUtf8(e.what()));
            }
        });
        updateList();
        dialog.exec();
    }
    void choose_image() {
        pause();
        release_keys();
        LaunchDialog dialog(this);
        if (dialog.exec() != QDialog::Accepted)
            return;
        guarded([&] { load(dialog.options(), true); });
    }
    void load(const aspem::LaunchOptions& options, bool start,
              const std::filesystem::path& state = {}) {
        if (!confirm_replace())
            return;
        auto boot = std::make_shared<aspem::BootInputs>(options);
        auto fresh = state.empty() ? boot->open() : aspem::restore_state(*boot, state);
        // Preserve the current running image on a failed open.
        timer_.stop();
        controls_.reset();
        machine_ = std::move(fresh);
        boot_ = std::move(boot);
        pending_import_ = false;
        program_name_->clear();
        source_view_->clear();
        memory_->clear();
        code_->clear();
        controls_ = std::make_unique<aspem::SessionControls>(machine_,
                                                             [this] { boot_->restart(machine_); });
        host_keys_.fill(false);
        mouse_keys_.fill(false);
        if (!state.empty())
            controls_->initialize_restored_inputs();
        setWindowTitle("Aspem — " + QFileInfo(show_path(options.image)).fileName());
        remember_calculator(options);
        refresh_checkpoints();
        if (start)
            timer_.start();
        refresh();
    }
    static constexpr int layout_version = 1;
    static constexpr qsizetype max_layout_bytes = 64 * 1024;
    void set_colors(QColor ink, QColor paper) {
        if (!ink.isValid() || !paper.isValid() || ink == paper)
            return;
        lcd_->ink = ink;
        lcd_->paper = paper;
        monitor_->ink = ink;
        monitor_->paper = paper;
        monitor_->update();
        lcd_->update();
    }
    void restore_window_settings(QSettings& settings) {
        set_colors(settings.value("lcd/ink").value<QColor>(),
                   settings.value("lcd/paper").value<QColor>());
        layout_states_ = {};
        bool developer = false;
        if (settings.value("layout/schema").toInt() == layout_version) {
            const auto read_state = [&](const char* key) {
                auto bytes = settings.value(key).toByteArray();
                if (bytes.size() > max_layout_bytes)
                    bytes.clear();
                return bytes;
            };
            layout_states_[0] = read_state("layout/calculator");
            layout_states_[1] = read_state("layout/developer");
            developer = settings.value("layout/active").toString() == "developer";
            const auto geometry = read_state("layout/geometry");
            if (!geometry.isEmpty())
                restoreGeometry(geometry);
        }
        layout_initialized_ = false;
        apply_layout(developer);
    }
    void save_window_settings(QSettings& settings) {
        layout_states_[developer_mode_ ? 1 : 0] = saveState(layout_version);
        settings.setValue("lcd/ink", lcd_->ink);
        settings.setValue("lcd/paper", lcd_->paper);
        settings.setValue("layout/schema", layout_version);
        settings.setValue("layout/active", developer_mode_ ? "developer" : "calculator");
        settings.setValue("layout/calculator", layout_states_[0]);
        settings.setValue("layout/developer", layout_states_[1]);
        settings.setValue("layout/geometry", saveGeometry());
        settings.sync();
    }
    void apply_layout(bool developer, bool reset = false) {
        if (layout_initialized_ && developer == developer_mode_ && !reset)
            return;
        if (layout_initialized_ && developer != developer_mode_)
            layout_states_[developer_mode_ ? 1 : 0] = saveState(layout_version);
        if (isVisible() && developer != developer_mode_ && !isMaximized() && !isFullScreen()) {
            const auto area = screen()->availableGeometry();
            resize(std::min(developer ? 1320 : 474, area.width() - 32),
                   std::min(std::max(746, height()), area.height() - 56));
        }
        developer_mode_ = developer;
        layout_initialized_ = true;
        calculator_layout_->setChecked(!developer);
        developer_layout_->setChecked(developer);
        const auto& saved = layout_states_[developer ? 1 : 0];
        if (!reset && !saved.isEmpty() && restoreState(saved, layout_version)) {
            refresh();
            return;
        }
        program_dock_->hide();
        variables_dock_->hide();
        screen_dock_->hide();
        if (developer) {
            setDockNestingEnabled(true);
            for (auto* dock : {debug_dock_, code_dock_, trace_dock_}) {
                dock->setFloating(false);
                removeDockWidget(dock);
            }
            addDockWidget(Qt::RightDockWidgetArea, debug_dock_);
            splitDockWidget(debug_dock_, code_dock_, Qt::Horizontal);
            addDockWidget(Qt::RightDockWidgetArea, trace_dock_);
            tabifyDockWidget(code_dock_, trace_dock_);
            tabifyDockWidget(debug_dock_, variables_dock_);
            variables_dock_->show();
            debug_dock_->raise();
            tabifyDockWidget(code_dock_, program_dock_);
            program_dock_->show();
            debug_dock_->show();
            code_dock_->show();
            trace_dock_->show();
            code_dock_->raise();
            resizeDocks({debug_dock_, code_dock_}, {405, 445}, Qt::Horizontal);
        } else {
            for (auto* dock : {debug_dock_, code_dock_, trace_dock_})
                dock->hide();
        }
        refresh();
    }
    std::unique_ptr<Window> fork_window() {
        if (!controls_ || !boot_ || instances_.size() >= 3)
            throw std::runtime_error("Fork requires a loaded calculator; at most three windows");
        auto child = std::make_unique<Window>();
        child->set_colors(lcd_->ink, lcd_->paper);
        child->boot_ = boot_;
        child->pending_import_ = pending_import_;
        child->controls_ = std::make_unique<aspem::SessionControls>(
            child->machine_, [window = child.get()] { window->boot_->restart(window->machine_); });
        controls_->fork_into(*child->controls_);
        child->recent_ = recent_;
        child->refresh_recent_menu();
        child->layout_states_ = layout_states_;
        child->layout_states_[developer_mode_ ? 1 : 0] = saveState(layout_version);
        child->layout_initialized_ = false;
        child->apply_layout(developer_mode_);
        child->setWindowTitle(windowTitle() + " (fork)");
        child->refresh_checkpoints();
        child->refresh();
        return child;
    }
    void restore_portable(const std::filesystem::path& path) {
        if (!confirm_replace())
            return;
        controls_->restore_portable(*boot_, path);
        pending_import_ = false;
        host_keys_.fill(false);
        mouse_keys_.fill(false);
        memory_->clear();
        code_->clear();
    }
    void refresh_checkpoints() {
        if (!checkpoint_create_)
            return;
        const auto saved = controls_ ? controls_->checkpoints()
                                     : std::vector<aspem::SessionControls::CheckpointInfo>{};
        checkpoint_create_->setEnabled(controls_ && controls_->fault().empty() &&
                                       saved.size() < aspem::SessionControls::max_checkpoints);
        checkpoint_restore_->clear();
        checkpoint_drop_->clear();
        for (const auto& entry : saved) {
            const auto label =
                QStringLiteral("Checkpoint %1 — %2 slots").arg(entry.id).arg(entry.elapsed_slots);
            connect(checkpoint_restore_->addAction(label), &QAction::triggered, this,
                    [this, id = entry.id] {
                        pause();
                        guarded([&] {
                            if (!confirm_replace())
                                return;
                            controls_->checkpoint_restore(id);
                            host_keys_.fill(false);
                            mouse_keys_.fill(false);
                            memory_->clear();
                            code_->clear();
                        });
                    });
            connect(checkpoint_drop_->addAction(label), &QAction::triggered, this,
                    [this, id = entry.id] { guarded([&] { controls_->checkpoint_drop(id); }); });
        }
        checkpoint_restore_->setEnabled(!saved.empty());
        checkpoint_drop_->setEnabled(!saved.empty());
    }
    void build_system_inspector() {
        auto* panel = new QWidget(system_tabs_);
        auto* layout = new QVBoxLayout(panel);
        inspector_target_ = new QComboBox(panel);
        inspector_target_->addItem("ARM banks / CP15 / TLB");
        auto* inspect_row = new QHBoxLayout;
        inspect_row->addWidget(inspector_target_, 1);
        auto* update = new QPushButton(ui("Refresh"), panel);
        inspect_row->addWidget(update);
        layout->addLayout(inspect_row);
        inspector_text_ = new QPlainTextEdit(panel);
        inspector_text_->setReadOnly(true);
        inspector_text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        layout->addWidget(inspector_text_, 1);
        auto* form = new QFormLayout;
        translate_address_ = new QLineEdit("0x00000000", panel);
        translate_access_ = new QComboBox(panel);
        translate_access_->addItems({"Read", "Write", "Fetch"});
        translate_privilege_ = new QComboBox(panel);
        translate_privilege_->addItems({"Current mode", "User", "Privileged"});
        form->addRow(ui("Virtual address"), translate_address_);
        form->addRow(ui("Access"), translate_access_);
        form->addRow(ui("Privilege"), translate_privilege_);
        layout->addLayout(form);
        auto* translate = new QPushButton(ui("Preview translation"), panel);
        layout->addWidget(translate);
        translation_text_ = new QLabel(ui("No translation sampled."), panel);
        translation_text_->setWordWrap(true);
        translation_text_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(translation_text_);
        system_tabs_->addTab(panel, ui("System inspector"));
        connect(system_tabs_, &QTabWidget::currentChanged, this, [this](int) { refresh_system(); });
        connect(inspector_target_, &QComboBox::currentIndexChanged, this,
                [this](int) { refresh_system(); });
        connect(update, &QPushButton::clicked, this, [this] { refresh_system(); });
        connect(translate, &QPushButton::clicked, this, [this] {
            if (!machine_)
                return;
            guarded([&] { inspect_translation(); });
        });
    }
    void refresh_system() {
        if (!system_tabs_ || system_tabs_->currentIndex() != 1 || !inspector_text_)
            return;
        if (!machine_) {
            inspector_text_->setPlainText(ui("No calculator loaded."));
            translation_text_->setText(ui("No translation sampled."));
            return;
        }
        if (inspector_target_->count() == 1) {
            std::array<AspemDebugDevice, 40> devices{};
            const auto n =
                aspem_machine_inspect_devices(machine_.get(), devices.data(), devices.size());
            const QSignalBlocker blocker(inspector_target_);
            for (size_t i = 0; i < std::min(n, devices.size()); ++i) {
                const auto& d = devices[i];
                QString name = QString::fromLatin1(d.name);
                name.remove(0, name.startsWith("stmp3770-") ? 9 : 0);
                inspector_target_->addItem(name + "  " + hex32(d.base),
                                           QVariant::fromValue(d.base));
            }
        }
        QString output =
            QStringLiteral("Sampled at slot %1\n\n").arg(aspem_machine_slots(machine_.get()));
        if (inspector_target_->currentIndex() == 0) {
            AspemDebugCpu state{};
            if (!aspem_machine_inspect_cpu(machine_.get(), &state))
                return;
            const auto& c = state.cpu;
            output += "Mode " +
                      QString::fromLatin1(aspem::SessionControls::cpu_mode_name(c.cpsr)).toUpper() +
                      "  CPSR " + hex32(c.cpsr) + '\n';
            output += "SCTLR " + hex32(c.control) + "  TTB " + hex32(c.ttb) + '\n';
            output += "DACR  " + hex32(c.domain) + "  PID " + hex32(c.pid) + '\n';
            output += "DFSR  " + hex32(c.dfsr) + "  IFSR " + hex32(c.ifsr) + '\n';
            output += "FAR   " + hex32(c.far) + "  LOCK " + hex32(state.lockdown) + "\n\n";
            output += "Mode       SP           LR           SPSR\n";
            for (const auto& bank : state.banks) {
                const auto mode =
                    QString::fromLatin1(aspem::SessionControls::cpu_mode_name(bank.mode)).toUpper();
                output += QStringLiteral("%1  %2  %3  %4\n")
                              .arg(mode, -4)
                              .arg(hex32(bank.r8_r14[5]), hex32(bank.r8_r14[6]),
                                   bank.has_spsr ? hex32(bank.spsr) : "—");
            }
            for (unsigned i : {0u, 1u}) {
                output += i ? "\nFIQ R8–R12\n" : "\nShared R8–R12\n";
                for (unsigned j = 0; j < 5; ++j)
                    output +=
                        QStringLiteral("R%1  %2\n").arg(j + 8).arg(hex32(state.banks[i].r8_r14[j]));
            }
            output += QStringLiteral("\nTLB: %1 valid entries; normal victim %2\n")
                          .arg(state.tlb_count)
                          .arg(state.next_victim);
            for (size_t i = 0; i < state.tlb_count; ++i) {
                const auto& e = state.tlb[i];
                output += QStringLiteral("%1 %2 → %3\n   %4 B  AP=%5 D=%6%7\n")
                              .arg(e.slot, 2)
                              .arg(hex32(e.virtual_base), hex32(e.physical_base))
                              .arg(e.mask + 1u)
                              .arg(e.ap)
                              .arg(e.domain)
                              .arg(e.preserved ? "  locked" : "");
            }
        } else {
            const auto base = inspector_target_->currentData().toUInt();
            std::array<AspemDebugField, 64> fields{};
            const auto count =
                aspem_machine_inspect_fields(machine_.get(), base, fields.data(), fields.size());
            output += inspector_target_->currentText() + "\n\n";
            if (!count)
                output += "No passive field view yet. MMIO is not read by this inspector.\n";
            for (size_t i = 0; i < std::min(count, fields.size()); ++i)
                output +=
                    QStringLiteral("%1  0x%2\n")
                        .arg(QString::fromLatin1(fields[i].name), -22)
                        .arg(static_cast<qulonglong>(fields[i].value), 8, 16, QLatin1Char('0'));
        }
        if (inspector_text_->toPlainText() != output)
            inspector_text_->setPlainText(output);
    }
    void inspect_translation() {
        AspemArmState cpu{};
        aspem_machine_state(machine_.get(), &cpu);
        const auto privilege = translate_privilege_->currentIndex();
        const bool user = privilege == 1 || (privilege == 0 && (cpu.cpsr & 31u) == 0x10);
        AspemDebugTranslation t{};
        if (!aspem_machine_inspect_translation(
                machine_.get(), parse_address(translate_address_->text()),
                static_cast<unsigned>(translate_access_->currentIndex()), user, &t))
            throw std::runtime_error("Translation inspection unavailable");
        QString result = QStringLiteral("Slot %1 · %2 · %3\nVA %4 · MVA %5\n")
                             .arg(aspem_machine_slots(machine_.get()))
                             .arg(user ? "User" : "Privileged",
                                  aspem::SessionControls::translation_source_name(t.source),
                                  hex32(t.address), hex32(t.mva));
        if (t.status == ASPEM_TRANSLATION_OK)
            result += "PA " + hex32(t.physical);
        else if (t.status == ASPEM_TRANSLATION_FAULT)
            result += "MMU fault " + hex32(t.fault_status);
        else if (t.status == ASPEM_TRANSLATION_TABLE_UNAVAILABLE)
            result += "Table unavailable at " + hex32(t.table_address);
        else
            result += "Unsupported endian mode";
        translation_text_->setText(result);
    }
    void build_debugger() {
        debug_dock_ = new QDockWidget(ui("CPU and memory"), this);
        debug_dock_->setObjectName("CpuMemoryDock");
        system_tabs_ = new QTabWidget(debug_dock_);
        auto* panel = new QWidget(system_tabs_);
        auto* layout = new QVBoxLayout(panel);
        registers_ = new QPlainTextEdit(panel);
        registers_->setReadOnly(true);
        registers_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        layout->addWidget(registers_, 3);
        auto* row = new QHBoxLayout;
        address_ = new QLineEdit("0x00000000", panel);
        auto* read = new QPushButton(ui("Read 64 bytes"), panel);
        row->addWidget(address_);
        row->addWidget(read);
        layout->addLayout(row);
        memory_ = new QPlainTextEdit(panel);
        memory_->setReadOnly(true);
        memory_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        layout->addWidget(memory_, 2);
        connect(read, &QPushButton::clicked, this, [this] {
            if (!machine_)
                return;
            guarded([&] {
                const auto addr = parse_address(address_->text());
                std::array<uint8_t, 64> bytes{};
                if (!aspem_machine_peek(machine_.get(), addr, bytes.data(), bytes.size()))
                    throw std::invalid_argument("Range is not readable physical backing memory");
                QString output;
                for (size_t i = 0; i < bytes.size(); ++i) {
                    if (i % 8 == 0)
                        output += hex32(addr + static_cast<uint32_t>(i)) + "  ";
                    output += QStringLiteral("%1 ").arg(bytes[i], 2, 16, QLatin1Char('0'));
                    if (i % 8 == 7)
                        output += '\n';
                }
                memory_->setPlainText(output);
            });
        });
        auto* bp = new QHBoxLayout;
        auto* add = new QPushButton(ui("Add PC breakpoint…"), panel);
        auto* clear = new QPushButton(ui("Clear"), panel);
        bp->addWidget(add);
        bp->addWidget(clear);
        layout->addLayout(bp);
        connect(add, &QPushButton::clicked, this, [this] {
            if (!controls_)
                return;
            pause();
            QDialog dialog(this);
            dialog.setWindowTitle("PC breakpoint");
            auto* form = new QFormLayout(&dialog);
            auto* address = new QLineEdit(address_->text(), &dialog);
            auto* reg = new QComboBox(&dialog);
            reg->addItem("Always");
            for (uint32_t i = 0; i <= 16; ++i)
                reg->addItem(
                    QString::fromStdString(aspem::SessionControls::breakpoint_register_name(i))
                        .toUpper());
            auto* mask = new QLineEdit("0xffffffff", &dialog);
            auto* value = new QLineEdit("0x00000000", &dialog);
            form->addRow(ui("Virtual PC"), address);
            form->addRow(ui("Register"), reg);
            form->addRow(ui("Bit mask"), mask);
            form->addRow(ui("Equals"), value);
            mask->setEnabled(false);
            value->setEnabled(false);
            connect(reg, &QComboBox::currentIndexChanged, &dialog, [mask, value](int index) {
                mask->setEnabled(index != 0);
                value->setEnabled(index != 0);
            });
            auto* buttons =
                new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            form->addRow(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() == QDialog::Accepted)
                guarded([&] {
                    const auto pc = parse_address(address->text());
                    if (reg->currentIndex() == 0) {
                        controls_->change_breakpoint(pc, true);
                    } else {
                        const auto bits = parse_address(mask->text());
                        if (!bits)
                            throw std::invalid_argument(
                                "Conditional breakpoint requires a nonzero mask");
                        controls_->change_breakpoint(pc, true,
                                                     static_cast<uint32_t>(reg->currentIndex() - 1),
                                                     bits, parse_address(value->text()));
                    }
                });
        });
        connect(clear, &QPushButton::clicked, this, [this] {
            if (controls_) {
                controls_->clear_breakpoints();
                refresh();
            }
        });
        auto* watch_row = new QHBoxLayout;
        auto* add_watch = new QPushButton(ui("Watch data…"), panel);
        auto* clear_watch = new QPushButton(ui("Clear watches"), panel);
        watch_row->addWidget(add_watch);
        watch_row->addWidget(clear_watch);
        layout->addLayout(watch_row);
        connect(add_watch, &QPushButton::clicked, this, [this] {
            if (!controls_)
                return;
            pause();
            QDialog dialog(this);
            dialog.setWindowTitle("Data watchpoint");
            auto* form = new QFormLayout(&dialog);
            auto* address = new QLineEdit(address_->text(), &dialog);
            auto* length = new QLineEdit("4", &dialog);
            auto* space = new QComboBox(&dialog);
            space->addItems({"Virtual", "Physical"});
            auto* access = new QComboBox(&dialog);
            access->addItems({"Read", "Write", "Read or write"});
            access->setCurrentIndex(2);
            form->addRow(ui("Start address"), address);
            form->addRow(ui("Bytes"), length);
            form->addRow(ui("Address space"), space);
            form->addRow(ui("Access"), access);
            auto* buttons =
                new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            auto* remove = buttons->addButton("Remove", QDialogButtonBox::ActionRole);
            form->addRow(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            connect(remove, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
            const auto result = dialog.exec();
            if (result == QDialog::Accepted || result == 2)
                guarded([&] {
                    AspemWatchpoint watch{parse_address(address->text()), 0, 0,
                                          space->currentIndex() == 1};
                    if (result == QDialog::Accepted) {
                        watch.length = parse_address(length->text());
                        watch.access = static_cast<uint32_t>(access->currentIndex() + 1);
                    }
                    controls_->change_watchpoint(watch, result == QDialog::Accepted);
                });
        });
        connect(clear_watch, &QPushButton::clicked, this, [this] {
            if (controls_) {
                controls_->clear_watchpoints();
                refresh();
            }
        });
        system_tabs_->addTab(panel, ui("CPU / memory"));
        build_system_inspector();
        debug_dock_->setWidget(system_tabs_);
        code_dock_ = new QDockWidget(ui("Instructions"), this);
        auto* code_dock = code_dock_;
        code_dock->setObjectName("InstructionDock");
        auto* code_panel = new QWidget(code_dock);
        auto* code_layout = new QVBoxLayout(code_panel);
        auto* code_row = new QHBoxLayout;
        code_address_ = new QLineEdit("PC", code_panel);
        code_mode_ = new QComboBox(code_panel);
        code_mode_->addItems({ui("Auto"), "ARM", "Thumb"});
        code_space_ = new QComboBox(code_panel);
        code_space_->addItems({ui("Virtual"), ui("Physical")});
        auto* inspect = new QPushButton(ui("Inspect"), code_panel);
        code_row->addWidget(code_address_);
        code_row->addWidget(code_mode_);
        code_row->addWidget(code_space_);
        code_row->addWidget(inspect);
        code_layout->addLayout(code_row);
        code_ = new QPlainTextEdit(code_panel);
        code_->setReadOnly(true);
        code_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        code_layout->addWidget(code_);
        connect(inspect, &QPushButton::clicked, this, [this] {
            if (machine_)
                guarded([&] { inspect_code(); });
        });
        code_dock->setWidget(code_panel);
        addDockWidget(Qt::RightDockWidgetArea, code_dock);
        code_dock->hide();
        connect(code_dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
            if (visible)
                refresh_code();
        });
        addDockWidget(Qt::RightDockWidgetArea, debug_dock_);
        trace_dock_ = new QDockWidget(ui("Execution trace"), this);
        trace_dock_->setObjectName("TraceDock");
        auto* trace_panel = new QWidget(trace_dock_);
        auto* trace_layout = new QVBoxLayout(trace_panel);
        auto* actions = new QHBoxLayout;
        trace_mode_ = new QComboBox(trace_panel);
        trace_mode_->addItems(
            {ui("Instructions"), ui("Exceptions"), ui("Mixed"), ui("Data accesses")});
        actions->addWidget(trace_mode_);
        trace_start_ = new QPushButton(ui("Start capture"), trace_panel);
        trace_stop_ = new QPushButton(ui("Stop"), trace_panel);
        trace_clear_ = new QPushButton(ui("Clear"), trace_panel);
        actions->addWidget(trace_start_);
        actions->addWidget(trace_stop_);
        actions->addWidget(trace_clear_);
        trace_layout->addLayout(actions);
        trace_label_ = new QLabel(trace_panel);
        trace_layout->addWidget(trace_label_);
        trace_text_ = new QPlainTextEdit(trace_panel);
        trace_text_->setReadOnly(true);
        trace_text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        trace_text_->setLineWrapMode(QPlainTextEdit::NoWrap);
        trace_layout->addWidget(trace_text_);
        auto* follow = new QHBoxLayout;
        follow_code_ = new QPushButton(ui("Show instruction"), trace_panel);
        follow_data_ = new QPushButton(ui("Show memory"), trace_panel);
        follow->addWidget(follow_code_);
        follow->addWidget(follow_data_);
        trace_layout->addLayout(follow);
        connect(trace_text_, &QPlainTextEdit::cursorPositionChanged, this,
                [this] { update_follow(); });
        connect(follow_code_, &QPushButton::clicked, this, [this] {
            const auto* row = selected_trace();
            if (!row)
                return;
            const auto pc = row->data.width     ? row->data.pc
                            : row->is_exception ? row->exception.pc
                                                : row->instruction.pc;
            const bool thumb = row->data.width     ? row->data.thumb
                               : row->is_exception ? (row->exception.cpsr & 32u) != 0
                                                   : row->instruction.width == 2;
            code_address_->setText(hex32(pc));
            code_space_->setCurrentIndex(0);
            code_mode_->setCurrentIndex(thumb ? 2 : 1);
            code_dock_->show();
            code_dock_->raise();
            guarded([&] { inspect_code(); });
        });
        connect(follow_data_, &QPushButton::clicked, this, [this, read] {
            const auto* row = selected_trace();
            if (!row || !row->data.width)
                return;
            const auto pa = row->data.physical_address;
            address_->setText(hex32(pa & ~uint32_t(63)));
            memory_->clear();
            system_tabs_->setCurrentIndex(0);
            debug_dock_->show();
            debug_dock_->raise();
            read->click();
            if (memory_->toPlainText().isEmpty())
                return;
            const int offset = int(pa & 63);
            auto cursor = memory_->textCursor();
            cursor.movePosition(QTextCursor::Start);
            if (offset >= 8)
                cursor.movePosition(QTextCursor::NextBlock, QTextCursor::MoveAnchor, offset / 8);
            cursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, 12 + 3 * (offset % 8));
            cursor.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor, 2);
            memory_->setTextCursor(cursor);
            memory_->setFocus();
        });
        connect(trace_start_, &QPushButton::clicked, this, [this] {
            if (controls_)
                guarded([&] {
                    controls_->trace_start(1024, static_cast<aspem::SessionControls::TraceMode>(
                                                     trace_mode_->currentIndex()));
                });
        });
        connect(trace_stop_, &QPushButton::clicked, this, [this] {
            if (controls_)
                guarded([&] { controls_->trace_stop(); });
        });
        connect(trace_clear_, &QPushButton::clicked, this, [this] {
            if (controls_)
                guarded([&] { controls_->trace_clear(); });
        });
        trace_dock_->setWidget(trace_panel);
        addDockWidget(Qt::RightDockWidgetArea, trace_dock_);
        trace_dock_->hide();
        connect(trace_dock_, &QDockWidget::visibilityChanged, this, [this](bool visible) {
            if (visible)
                refresh_trace();
        });
    }
    const aspem::SessionControls::TraceRow* selected_trace() const {
        const auto index = trace_text_->textCursor().blockNumber();
        if (!controls_ || timer_.isActive() || index < 0 || size_t(index) >= shown_trace_.size())
            return nullptr;
        return &shown_trace_[size_t(index)];
    }
    void update_follow() {
        const auto* row = selected_trace();
        follow_code_->setEnabled(row);
        follow_data_->setEnabled(row && row->data.width);
    }
    void refresh_trace() {
        if (!trace_dock_ || !trace_dock_->isVisible())
            return;
        const bool loaded = bool(controls_);
        const auto info = loaded ? controls_->trace_info() : aspem::SessionControls::TraceInfo{};
        trace_start_->setEnabled(loaded && controls_->fault().empty() && !info.active);
        trace_mode_->setEnabled(!info.active);
        trace_stop_->setEnabled(info.active);
        trace_clear_->setEnabled(info.count != 0);
        trace_label_->setText(ui("%1 — %2/%3 retained, %4 overwritten")
                                  .arg(info.active ? ui("Capturing") : ui("Stopped"))
                                  .arg(info.count)
                                  .arg(info.capacity)
                                  .arg(info.dropped));
        if (!loaded) {
            shown_trace_.clear();
            trace_text_->clear();
            update_follow();
            return;
        }
        // Do not repeatedly disassemble a full trace during continuous run.
        // When paused or capture stops, render the newest 128 recorded rows.
        if (info.active && timer_.isActive()) {
            update_follow();
            return;
        }
        QString output;
        shown_trace_ = controls_->trace_read(128);
        for (const auto& entry : shown_trace_) {
            if (entry.data.width) {
                const auto& row = entry.data;
                output += QStringLiteral("%1  %2  %3%4  VA=%5  PA=%6  %7\n")
                              .arg(row.slot)
                              .arg(hex32(row.pc))
                              .arg(row.write ? "W" : "R")
                              .arg(row.width * 8)
                              .arg(hex32(row.virtual_address))
                              .arg(hex32(row.physical_address))
                              .arg(hex32(row.value));
                continue;
            }
            if (entry.is_exception) {
                const auto& row = entry.exception;
                output += QStringLiteral("%1  %2  [%3] → %4  LR=%5")
                              .arg(row.slot)
                              .arg(hex32(row.pc))
                              .arg(aspem::SessionControls::exception_name(row.vector_offset))
                              .arg(hex32(row.vector))
                              .arg(hex32(row.link));
                if (row.vector_offset == 0xc || row.vector_offset == 0x10)
                    output += QStringLiteral("  FSR=%1  Address=%2")
                                  .arg(hex32(row.fault_status))
                                  .arg(hex32(row.fault_address));
                output += '\n';
                continue;
            }
            const auto& row = entry.instruction;
            output += QStringLiteral("%1  %2  %3  %4  → %5%6\n")
                          .arg(row.slot)
                          .arg(hex32(row.pc))
                          .arg(QString::fromStdString(
                              aspem::instruction_hex(row.opcode, row.width == 2 ? 4 : 8)))
                          .arg(QString::fromStdString(row.width == 2
                                                          ? aspem::thumb_preview(row.pc, row.opcode)
                                                          : aspem::arm_preview(row.pc, row.opcode)))
                          .arg(hex32(row.next_pc))
                          .arg(row.step_ok ? "" : "  [fault]");
        }
        if (trace_text_->toPlainText() != output)
            trace_text_->setPlainText(output);
        update_follow();
    }
    void inspect_code() {
        AspemArmState cpu{};
        aspem_machine_state(machine_.get(), &cpu);
        const bool virt = code_space_->currentIndex() == 0;
        const bool at_pc = code_address_->text().trimmed().compare("PC", Qt::CaseInsensitive) == 0;
        if (at_pc && !virt)
            throw std::invalid_argument("Physical instruction view requires an address");
        const auto address = at_pc ? cpu.registers[15] : parse_address(code_address_->text());
        const bool thumb = code_mode_->currentIndex() == 2 ||
                           (code_mode_->currentIndex() == 0 && (cpu.cpsr & 32u));
        const auto view = aspem::inspect_instructions(machine_.get(), address, 16, thumb, virt,
                                                      controls_->breakpoints());
        QString output;
        for (const auto& row : view.rows) {
            output += QString(row.pc ? ">" : " ") + (row.breakpoint ? "* " : "  ") +
                      hex32(row.address) + "  ";
            if (row.readable)
                output +=
                    QString::fromStdString(aspem::instruction_hex(row.opcode, thumb ? 4 : 8)) +
                    "  " + QString::fromStdString(row.mnemonic);
            else
                output += "<unavailable>";
            output += '\n';
        }
        code_->setPlainText(output);
    }
    void refresh_code() {
        if (!controls_ || !code_dock_->isVisible() || timer_.isActive() ||
            code_address_->text() != "PC" || code_mode_->currentIndex() != 0 ||
            code_space_->currentIndex() != 0)
            return;
        try {
            inspect_code();
        } catch (const std::exception& error) {
            code_->setPlainText(QString::fromUtf8(error.what()));
        }
    }
    void refresh() {
        if (!lcd_ || !run_ || !usb_)
            return;
        lcd_->capture(machine_.get());
        if (monitor_->isVisible())
            monitor_->capture(machine_.get());
        if (copy_)
            copy_->setEnabled(bool(machine_));
        const bool loaded = bool(controls_);
        const bool ready = loaded && controls_->fault().empty();
        for (unsigned code = 0; code < key_buttons_.size(); ++code) {
            if (auto* button = key_buttons_[code]) {
                button->setEnabled(ready);
                button->set_guest_pressed(loaded && controls_->key_pressed(code));
            }
        }
        run_->setEnabled(ready && !timer_.isActive());
        pause_->setEnabled(loaded && timer_.isActive());
        step_->setEnabled(ready && !timer_.isActive());
        restart_->setEnabled(loaded);
        fork_->setEnabled(ready);
        save_state_->setEnabled(ready);
        restore_state_->setEnabled(loaded);
        release_keys_->setEnabled(ready);
        const bool storage_ready = ready && boot_->options().kind == aspem::ImageKind::Nand &&
                                   !controls_->usb_connected() &&
                                   !aspem_machine_powered_off(machine_.get());
        if ((program_dock_->isVisible() || variables_dock_->isVisible()) &&
            (!timer_.isActive() || !hp_refresh_.isValid() || hp_refresh_.elapsed() >= 175)) {
            refresh_hp();
            hp_refresh_.start();
        }
        program_dock_->widget()->setEnabled(storage_ready);
        storage_->setEnabled(storage_ready);
        new_program_->setEnabled(storage_ready);
        import_program_->setEnabled(storage_ready);
        usb_->setEnabled(ready);
        battery_->setEnabled(ready);
        const QSignalBlocker block(usb_);
        usb_->setChecked(loaded && controls_->usb_connected());
        refresh_trace();
        if (!timer_.isActive() && debug_dock_->isVisible())
            refresh_system();
        if (!loaded) {
            statusBar()->showMessage(
                ui("Open a virtual calculator to begin. Inputs are read-only."));
            registers_->setPlainText(ui("No calculator loaded."));
            return;
        }
        AspemArmState cpu{};
        AspemOcromStatus rom{};
        aspem_machine_state(machine_.get(), &cpu);
        aspem_machine_ocrom_status(machine_.get(), &rom);
        QString info;
        for (unsigned i = 0; i < 16; ++i)
            info += QStringLiteral("R%1  %2\n").arg(i, 2).arg(hex32(cpu.registers[i]));
        info += "CPSR " + hex32(cpu.cpsr) + "\nTTB  " + hex32(cpu.ttb) + '\n';
        info += QStringLiteral("Slots %1\nTime %2 s\nOCROM missing reads: %3\n")
                    .arg(aspem_machine_slots(machine_.get()))
                    .arg(static_cast<double>(aspem_machine_time(machine_.get())) / 1e9, 0, 'f', 3)
                    .arg(rom.unbacked_reads);
        info +=
            "Launch identity: " + QString::fromStdString(boot_->identity().substr(0, 16)) + "…\n";
        info += "PC breakpoints:\n";
        for (const auto& bp : controls_->breakpoint_details()) {
            info += hex32(bp.address);
            if (bp.mask)
                info += "  (" +
                        QString::fromStdString(
                            aspem::SessionControls::breakpoint_register_name(bp.register_index))
                            .toUpper() +
                        " & " + hex32(bp.mask) + ") == " + hex32(bp.value);
            info += '\n';
        }
        info += "Data watchpoints:\n";
        for (const auto& watch : controls_->watchpoints())
            info += QStringLiteral("%1 %2 +%3 (%4)\n")
                        .arg(watch.physical ? "PA" : "VA", hex32(watch.address))
                        .arg(watch.length)
                        .arg(aspem::SessionControls::watch_access_name(watch.access));
        const auto& hit = controls_->last_watch_hit();
        if (hit.hit)
            info += QStringLiteral("Watch hit: %1 %2 bytes at PC %3\nVA %4  PA %5  value %6\n")
                        .arg(hit.write ? "Write" : "Read")
                        .arg(hit.width)
                        .arg(hex32(hit.pc), hex32(hit.virtual_address), hex32(hit.physical_address),
                             hex32(hit.value));
        if (debug_dock_->isVisible() && registers_->toPlainText() != info)
            registers_->setPlainText(info);
        // Follow the stopped PC without adding work to every running frame.
        refresh_code();
        const QString mode = !ready ? QString::fromStdString(controls_->fault())
                                    : (timer_.isActive() ? ui("Running")
                                       : hit.hit         ? ui("Watchpoint")
                                                         : ui("Paused"));
        statusBar()->showMessage(mode + " | PC " + hex32(cpu.registers[15]) +
                                 (aspem_machine_powered_off(machine_.get()) ? " | Guest OFF" : "") +
                                 (controls_->usb_connected() ? " | Virtual USB" : ""));
    }
    aspem::Machine machine_{nullptr, &aspem_machine_destroy};
    std::shared_ptr<const aspem::BootInputs> boot_;
    inline static QList<Window*> instances_;
    bool pending_import_{};
    int speed_percent_ = 100;
    QAction* battery_{};
    std::unique_ptr<aspem::SessionControls> controls_;
    std::array<bool, 81> host_keys_{}, mouse_keys_{};
    std::array<CalculatorKey*, 81> key_buttons_{};
    Lcd* lcd_{};
    Faceplate* face_{};
    QDockWidget* screen_dock_{};
    QDockWidget* program_dock_{};
    QDockWidget* variables_dock_{};
    QTableWidget* variables_{};
    QLabel* call_stack_{};
    QElapsedTimer hp_refresh_;
    bool typing_{};
    unsigned last_statement_{};
    QLineEdit* program_name_{};
    QPlainTextEdit* source_view_{};
    Lcd* monitor_{};
    QAction* copy_{};
    QDockWidget *debug_dock_{}, *code_dock_{}, *trace_dock_{};
    QLabel* trace_label_{};
    QPlainTextEdit* trace_text_{};
    std::vector<aspem::SessionControls::TraceRow> shown_trace_;
    QPushButton *follow_code_{}, *follow_data_{};
    QPushButton *trace_start_{}, *trace_stop_{}, *trace_clear_{};
    QComboBox* trace_mode_{};
    QTabWidget* system_tabs_{};
    QComboBox *inspector_target_{}, *translate_access_{}, *translate_privilege_{};
    QPlainTextEdit* inspector_text_{};
    QLineEdit* translate_address_{};
    QLabel* translation_text_{};
    QPlainTextEdit *registers_{}, *memory_{};
    QLineEdit* address_{};
    QLineEdit* code_address_{};
    QComboBox *code_mode_{}, *code_space_{};
    QPlainTextEdit* code_{};
    QAction *run_{}, *pause_{}, *step_{}, *restart_{}, *usb_{};
    QAction *calculator_layout_{}, *developer_layout_{};
    bool developer_mode_{}, layout_initialized_{}, persist_layout_{};
    std::array<QByteArray, 2> layout_states_;
    QAction* checkpoint_create_{};
    QAction* fork_{};
    QAction *save_state_{}, *restore_state_{}, *release_keys_{};
    QAction *storage_{}, *import_program_{}, *new_program_{};
    QMenu *checkpoint_restore_{}, *checkpoint_drop_{}, *recent_menu_{};
    QVariantList recent_;
    QActionGroup speed_targets_{this};
    QTimer timer_;
};
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("Aspem");
    app.setApplicationVersion("0.1.0-dev");
    app.setOrganizationName("Aspem");
    QCommandLineParser args;
    args.addHelpOption();
    args.addVersionOption();
    args.addOption({"language", "Interface language (system, en, zh_CN)", "locale", "system"});
    args.addOptions({{"smoke-test", "Run synthetic desktop checks"},
                     {"paused", "Start paused"},
                     {"developer", "Show developer layout"},
                     {"programs", "Show HP Programs beside the calculator"},
                     {"sram", ui("SRAM program"), "path"},
                     {"sb", ui("SB firmware"), "path"},
                     {"rom", "ROM reset image", "path"},
                     {"nand", "NAND boot image", "path"},
                     {"nand-image", "Independent NAND", "path"},
                     {"ocrom", "Matching 64 KiB OCROM", "path"},
                     {"nand-profile", "NAND profile", "profile", "legacy"},
                     {"nand-format", ui("NAND format"), "format", "normalized"},
                     {"chip-id", "CHIPID", "id", "0x37b00002"},
                     {"entry", ui("SRAM entry"), "address", "0"},
                     {"restore-state", "Matching machine state", "path"},
                     {"capture-window", "Write a new desktop PNG and exit", "path"}});
    args.process(app);
    const bool smoke = args.isSet("smoke-test");
    QTranslator translator;
    const auto language = args.value("language");
    if (language != "system" && language != "en" && language != "zh_CN") {
        qWarning("Unsupported language");
        return 1;
    }
    if (language == "zh_CN" ||
        (language == "system" && QLocale::system().language() == QLocale::Chinese)) {
        if (translator.load(":/i18n/aspem_zh_CN.qm"))
            app.installTranslator(&translator);
        else if (language == "zh_CN") {
            qWarning("Build with Qt Linguist tools to enable Chinese");
            return 1;
        }
    }
    auto window = std::make_unique<Window>(!smoke && !args.isSet("capture-window"));
    window->show();
    if (smoke) {
        try {
            return window->smoke_test() ? 0 : 1;
        } catch (const std::exception& error) {
            qWarning("Qt smoke test failed: %s", error.what());
            return 1;
        }
    }
    try {
        window->launch(args);
        if (args.isSet("capture-window")) {
            app.processEvents();
            QByteArray png;
            QBuffer buffer(&png);
            if (!buffer.open(QIODevice::WriteOnly) || !window->grab().save(&buffer, "PNG"))
                return 1;
            aspem::write_new_file(
                host_path(args.value("capture-window")),
                {reinterpret_cast<const uint8_t*>(png.constData()), size_t(png.size())});
            return 0;
        }
    } catch (const std::exception& error) {
        qWarning("%s", error.what());
        return 1;
    }
    window->setAttribute(Qt::WA_DeleteOnClose);
    window.release();
    return app.exec();
}
