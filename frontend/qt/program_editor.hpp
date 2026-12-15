// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../stock_storage.hpp"
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>

namespace aspem::desktop {
inline QString ui(const char* source) {
    return QCoreApplication::translate("Aspem", source);
}
inline QString decode_source(std::span<const uint8_t> data) {
    if (data.size() % 2)
        throw std::invalid_argument("Incomplete UTF-16LE code unit");
    QString text;
    text.reserve(static_cast<qsizetype>(data.size() / 2));
    for (size_t i = 0; i < data.size(); i += 2)
        text += QChar(ushort(data[i] | (unsigned(data[i + 1]) << 8)));
    if (!text.isValidUtf16())
        throw std::invalid_argument("Invalid UTF-16LE source");
    return text;
}

inline std::vector<uint8_t> encode_source(const QString& text) {
    std::vector<uint8_t> result;
    result.reserve(size_t(text.size()) * 2);
    for (QChar c : text) {
        result.push_back(uint8_t(c.unicode()));
        result.push_back(uint8_t(c.unicode() >> 8));
    }
    return result;
}

// Hold the original bytes separately. QTextDocument folds line endings on
// display, so opening and copying an unchanged program must bypass it.
class ProgramEditor final : public QDialog {
  public:
    using Import = std::function<void(const std::string&, const std::vector<uint8_t>&)>;
    ProgramEditor(QWidget* parent, std::vector<uint8_t> bytes, const Import& commit)
        : QDialog(parent), original_(std::move(bytes)) {
        setWindowTitle(ui("Program source"));
        resize(680, 540);
        auto* layout = new QVBoxLayout(this);
        auto* row = new QHBoxLayout;
        auto* search = new QLineEdit(this);
        search->setPlaceholderText(ui("Find in source"));
        auto* next = new QPushButton(ui("Next"), this);
        next->setAutoDefault(false);
        row->addWidget(search);
        row->addWidget(next);
        layout->addLayout(row);
        source_ = new QPlainTextEdit(this);
        source_->setLineWrapMode(QPlainTextEdit::NoWrap);
        source_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        source_->setPlainText(decode_source(original_));
        source_->document()->setModified(false);
        layout->addWidget(source_);
        auto* find = new QShortcut(QKeySequence::Find, this);
        connect(find, &QShortcut::activated, this, [search] {
            search->setFocus();
            search->selectAll();
        });
        connect(next, &QPushButton::clicked, this, [this, search] {
            const auto text = search->text();
            if (text.isEmpty() || source_->find(text))
                return;
            auto match = source_->document()->find(text);
            if (!match.isNull())
                source_->setTextCursor(match);
        });
        connect(search, &QLineEdit::returnPressed, next, &QPushButton::click);
        auto* name = new QLineEdit(this);
        name->setPlaceholderText(ui("New Program name (1–8 uppercase letters or digits)"));
        layout->addWidget(name);
        auto* status = new QLabel(this);
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        layout->addWidget(status);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        auto* save = buttons->addButton(ui("Import as new Program"), QDialogButtonBox::ActionRole);
        save->setAutoDefault(false);
        layout->addWidget(buttons);
        const auto check = [this, name, save, status] {
            const auto size = source_->document()->isModified()
                                  ? size_t(source_->toPlainText().size()) * 2
                                  : original_.size();
            status->setText(
                QStringLiteral("%1 / %2 bytes • UTF-16LE").arg(size).arg(max_program_import));
            save->setEnabled(size && size <= max_program_import && !name->text().isEmpty());
        };
        connect(name, &QLineEdit::textChanged, this, check);
        connect(source_, &QPlainTextEdit::textChanged, this, check);
        check();
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(save, &QPushButton::clicked, this, [this, name, status, commit] {
            try {
                auto bytes = source_bytes();
                auto id = name->text().toStdString();
                new_stock_program(id, bytes);
                commit(id, bytes);
                accept();
            } catch (const std::exception& e) {
                status->setText(QString::fromUtf8(e.what()));
            }
        });
    }
    std::vector<uint8_t> source_bytes() const {
        return source_->document()->isModified() ? encode_source(source_->toPlainText())
                                                 : original_;
    }
    void reject() override {
        if (source_->document()->isModified() &&
            QMessageBox::question(this, ui("Program source"), ui("Discard your edits?"),
                                  QMessageBox::Discard | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Discard)
            return;
        QDialog::reject();
    }

  private:
    QPlainTextEdit* source_{};
    std::vector<uint8_t> original_;
};
} // namespace aspem::desktop
