// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "program_editor.hpp"
#include <QApplication>
#include <QFontDatabase>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QToolTip>
#include <array>

namespace aspem::desktop {
// Mechanical coordinates in one 600 x 1224 drawing. The glass, visible matrix,
// molded status segments and the keypad do not share a uniform grid.
inline void lettering(QPainter& p, QRectF box, const QString& s, int px, QColor color,
                      int align = Qt::AlignCenter, bool strong = false) {
    QFont f(QStringLiteral("Jost"));
    f.setHintingPreference(QFont::PreferNoHinting);
    f.setWeight(strong ? QFont::Bold : QFont::Normal);
    f.setPixelSize(px);
    while (px > 7 && QFontMetricsF(f).horizontalAdvance(s) > box.width())
        f.setPixelSize(--px);
    p.setFont(f);
    p.setPen(color);
    p.drawText(box, align, s);
}

// HP 39gII User Guide, NW249-90001, "Getting started", pp. 3–4.
// Icon centres measured relative to the glass in the keyboard diagram.
inline void strip(QPainter& p, uint32_t bits, QColor ink, QColor glass) {
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    auto segment = [&](unsigned bit) {
        QColor c(ink);
        if (!(bits & bit))
            c.setAlpha(27);
        return c;
    };
    for (int i = 0; i < 2; ++i) {
        p.save();
        p.translate(i ? 100 : 43, 19);
        if (i)
            p.scale(-1, 1);
        p.setPen(Qt::NoPen);
        p.setBrush(segment(1u << i));
        p.drawRoundedRect(QRectF(-10, -6.5, 20, 13), 1.8, 1.8);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(glass, 2.35, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.drawPolyline(QPolygonF{{-2, -4}, {-6, 0}, {-2, 4}});
        p.drawPolyline(QPolygonF{{-5, 0}, {4.5, 0}, {4.5, 6.5}});
        p.restore();
    }
    lettering(p, {138, 6, 54, 24}, "A..Z", 20, segment(ASPEM_ANN_UPPER));
    lettering(p, {210, 6, 54, 24}, "a..z", 20, segment(ASPEM_ANN_LOWER));
    const auto sand = segment(ASPEM_ANN_BUSY);
    p.setPen(QPen(sand, 1.7));
    p.drawLine(287, 12, 301, 12);
    p.drawLine(287, 25, 301, 25);
    p.drawPolyline(QPolygonF{{288, 12}, {289, 16}, {299, 22}, {300, 25}});
    p.drawPolyline(QPolygonF{{300, 12}, {299, 16}, {289, 22}, {288, 25}});
    p.setPen(Qt::NoPen);
    p.setBrush(sand);
    p.drawPolygon(QPolygonF{{289, 24}, {294, 21}, {299, 24}});
    for (int i = 0; i < 2; ++i) {
        p.save();
        p.translate(356, 19);
        p.setBrush(segment(i ? ASPEM_ANN_RX : ASPEM_ANN_TX));
        // Both connectors are upright. Only the data arrows reverse.
        const double x = i ? 9. : -16.;
        p.drawRoundedRect(QRectF(x, -7, 7, 14), 1.8, 1.8);
        p.fillRect(QRectF(x + 1.6, -5.3, 3.8, 3.8), glass);
        if (i)
            p.rotate(180);
        p.drawPolygon(QPolygonF{{-7, -4}, {0, -4}, {0, -7}, {7, -1.4}, {-7, -1.4}});
        p.restore();
    }
    const auto outline = segment(ASPEM_ANN_BATTERY);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(outline, 1.8));
    p.drawPolyline(QPolygonF{{411, 16}, {411, 12}, {429, 12}, {429, 25}, {411, 25}, {411, 21}});
    p.fillRect(QRectF(430, 16, 2.5, 5), outline);
    for (unsigned i = 0; i < 4; i++)
        p.fillRect(QRectF(413.5 + 3.8 * i, 14.5, 2.15, 8), segment(ASPEM_ANN_BAR1 << i));
    p.restore();
}
class Lcd final : public QWidget {
  public:
    explicit Lcd(QWidget* parent) : QWidget(parent) {
        frame_.fill(255);
    }
    QColor ink{0x172020}, paper{0xc2cba9};
    bool loaded{};
    int rotation{};
    uint32_t segments{};
    void capture(const AspemMachine* machine) {
        loaded = machine != nullptr;
        segments = aspem_machine_annunciators(machine);
        if (!machine || !aspem_machine_frame(machine, frame_.data(), frame_.size()))
            frame_.fill(255);
        update();
    }
    QImage image() const {
        return QImage(frame_.data(), 256, 128, 256, QImage::Format_Grayscale8).copy();
    }
    QImage display_image() const {
        auto result = QImage(frame_.data(), 256, 128, 256, QImage::Format_Indexed8).copy();
        QList<QRgb> table;
        for (int i = 0; i < 256; i++) {
            auto mix = [i](int a, int b) { return (a * (255 - i) + b * i + 127) / 255; };
            table.append(qRgb(mix(ink.red(), paper.red()), mix(ink.green(), paper.green()),
                              mix(ink.blue(), paper.blue())));
        }
        result.setColorTable(table);
        return result;
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool sideways = rotation % 180;
        const auto scale = std::min((sideways ? height() : width()) / 476.,
                                    (sideways ? width() : height()) / 282.);
        p.translate(width() / 2., height() / 2.);
        p.rotate(rotation);
        p.scale(scale, scale);
        p.translate(-238, -141);
        QPainterPath clip;
        clip.addRoundedRect({0, 0, 476, 282}, 12, 12);
        p.setClipPath(clip);
        p.fillPath(clip, paper);
        QLinearGradient shade(0, 0, 0, 282);
        shade.setColorAt(0, QColor(0, 0, 0, 78));
        shade.setColorAt(.035, QColor(0, 0, 0, 14));
        shade.setColorAt(.72, Qt::transparent);
        shade.setColorAt(1, QColor(0, 0, 0, 16));
        p.fillPath(clip, shade);
        strip(p, segments, ink, paper);
        if (loaded) {
            p.setRenderHint(QPainter::SmoothPixmapTransform, scale * 438 < 256);
            p.drawImage(QRectF(19, 32, 438, 219), display_image());
        } else {
            lettering(p, {32, 94, 412, 62}, "Aspem", 39, ink);
            lettering(p, {32, 159, 412, 38}, ui("Open calculator…  •  Ctrl+O"), 21, ink);
        }
    }

  private:
    std::array<uint8_t, 256 * 128> frame_{};
};

struct Legend {
    const char* face;
    const char* shifted;
    const char* alpha;
};
inline constexpr std::array<Legend, 35> legends{
    {{"Vars", "Chars", "A"},  {"Math", "Cmds", "B"}, {"a b/c", "a/b d/c", "C"},
     {"X,T,θ,N", "EEX", "D"}, {"⟵", "Clear", ""},    {"SIN", "ASIN", "E"},
     {"COS", "ACOS", "F"},    {"TAN", "ATAN", "G"},  {"LN", "eˣ", "H"},
     {"LOG", "10ˣ", "I"},     {"x²", "√", "J"},      {"xʸ", "ⁿ√", "K"},
     {"(", "Copy", "L"},      {")", "Paste", "M"},   {"÷", "x⁻¹", "N"},
     {",", "Mem", "O"},       {"7", "List", "P"},    {"8", "{", "Q"},
     {"9", "}", "R"},         {"×", "!", "S"},       {"ALPHA", "alpha", ""},
     {"4", "Matrix", "T"},    {"5", "[", "U"},       {"6", "]", "V"},
     {"−", "∠", "W"},         {"SHIFT", "", ""},     {"1", "Prgm", "X"},
     {"2", "i", "Y"},         {"3", "π", "Z"},       {"+", "Σ", "_"},
     {"ON/C", "OFF", ""},     {"0", "Notes", "\""},  {".", "=", ":"},
     {"(−)", "ABS", ";"},     {"ENTER", "ANS", ""}}};
inline constexpr std::array<Legend, 6> appKeys{{{"Symb", "Setup", ""},
                                                {"Plot", "Setup", ""},
                                                {"Num", "Setup", ""},
                                                {"Home", "Modes", ""},
                                                {"Apps", "Info", ""},
                                                {"Views", "Help", ""}}};
// Button masks share the same angular sectors as the painted directional pad.
class CalculatorKey final : public QPushButton {
  public:
    CalculatorKey(QWidget* parent, const QString& label, int index)
        : QPushButton(label, parent), index_(index) {}
    void set_guest_pressed(bool v) {
        if (pressed_ != v) {
            pressed_ = v;
            update();
        }
    }
    bool guest_pressed() const {
        return pressed_;
    }
    int wedge() const {
        switch (index_) {
        case 9:
            return 0;
        case 10:
            return 1;
        case 15:
            return 2;
        case 14:
            return 3;
        default:
            return -1;
        }
    }
    QRectF design() const {
        if (index_ < 6)
            return {60. + index_ * 84., 501, 60, 35};
        if (wedge() >= 0)
            return {350, 553, 152, 152};
        if (index_ < 16)
            return {60. + 84 * ((index_ - 6) % 5), 563. + 77 * ((index_ - 6) / 5), 62, 46};
        const int i = index_ - 16;
        return {60. + 101 * (i % 5), 714. + (i / 5) * 65, 77., i < 15 ? 40. : 47.};
    }
    void arrange(const QTransform& t, int angle) {
        rotation_ = angle;
        setGeometry(t.mapRect(design()).toRect());
        if (wedge() < 0)
            return;
        QPainterPath sector;
        sector.moveTo(QRectF(rect()).center());
        sector.arcTo(QRectF(rect()), 45. - 90 * wedge() - rotation_, 90);
        sector.closeSubpath();
        QPainterPath center;
        center.addEllipse(QRectF(rect()).center(), width() * .07, height() * .07);
        setMask(QRegion((sector - center).toFillPolygon().toPolygon()));
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto box = design();
        const auto w = box.width(), h = box.height();
        p.translate(width() / 2., height() / 2.);
        p.rotate(rotation_);
        const bool sideways = rotation_ % 180;
        p.scale((sideways ? height() : width()) / w, (sideways ? width() : height()) / h);
        p.translate(-w / 2., -h / 2.);
        const bool down = pressed_ || isDown();
        if (wedge() >= 0) {
            if (down || underMouse())
                p.fillRect(QRectF(0, 0, w, h), QColor(20, 67, 90, down ? 86 : 22));
            p.translate(76, 76);
            p.rotate(90 * wedge());
            p.setPen(Qt::NoPen);
            p.setBrush(down ? QColor("#006497") : QColor("#646771"));
            p.drawPolygon(QPolygonF{{-5, -55}, {0, -61}, {5, -55}});
            return;
        }
        const bool soft = index_ < 6;
        const bool light = index_ >= 31;
        const int i = index_ - 16;
        const bool modifier = i == 20 || i == 25;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#39373c"));
        p.drawRoundedRect(QRectF(0, 0, w, h), 5, 5);
        p.setBrush(QColor("#656571"));
        p.drawRoundedRect(QRectF(1, 2, w - 2, h - 4), 4, 4);
        p.translate(0, down ? 3 : 0);
        QLinearGradient face(0, 1, 0, h - 3);
        QColor top = soft ? QColor("#daefec") : light ? QColor("#fcfbf7") : QColor("#e2e0dc");
        QColor base = soft ? QColor("#96c0c3") : light ? QColor("#c9c8cb") : QColor("#98979e");
        if (underMouse())
            top = top.lighter(115);
        if (down) {
            top = QColor("#9db2b9");
            base = QColor("#a7c3ce");
        }
        face.setColorAt(0, Qt::white);
        face.setColorAt(.12, top);
        face.setColorAt(.84, base);
        face.setColorAt(1, base.darker(120));
        p.setBrush(face);
        p.drawRoundedRect(QRectF(2, 1.5, w - 4, h - 5), 4, 4);
        const QColor dark("#18191e"), blue("#004f83"), red("#922e22");
        if (soft) {
            lettering(p, {2, 0, w - 4, h - 3}, text(), 18, dark, Qt::AlignCenter, true);
            return;
        }
        const auto& legend = i < 0 ? appKeys[(index_ - 6) / 5 * 3 + (index_ - 6) % 5] : legends[i];
        if (i == 2) {
            // The exchange symbol is a printed two-headed arrow. Some font
            // backends otherwise substitute a colour emoji on this key.
            auto exchange = [&](double cx, double cy, double radius, QColor ink) {
                p.setPen(QPen(ink, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawLine(QPointF(cx - radius, cy), QPointF(cx + radius, cy));
                for (int sign : {-1, 1}) {
                    const double tip = cx + sign * radius;
                    p.drawPolyline(QPolygonF{
                        {tip - 3 * sign, cy - 2.6}, {tip, cy}, {tip - 3 * sign, cy + 2.6}});
                }
            };
            lettering(p, {5, 1, 16, 20}, "a", 17, dark, Qt::AlignCenter, true);
            exchange(29, 12, 7, dark);
            lettering(p, {38, 1, 33, 20}, "b/c", 17, dark, Qt::AlignCenter, true);
            lettering(p, {4, 20, 19, 15}, "a/b", 12, blue, Qt::AlignCenter, true);
            exchange(29, 28, 5, blue);
            lettering(p, {35, 20, 21, 15}, "d/c", 12, blue, Qt::AlignCenter, true);
            lettering(p, {57, 20, 14, 15}, "C", 14, red);
            return;
        }
        if (modifier)
            p.fillRect(QRectF(6, 4, w - 12, 19), i == 20 ? QColor("#b0412b") : blue);
        const auto label = QString::fromUtf8(legend.face);
        const int fontSize = modifier                     ? 15
                             : light && label.size() == 1 ? 24
                             : i >= 10 && i <= 14         ? 19
                                                          : 17;
        lettering(p, {5, 1, w - 10, h * .53}, label, fontSize, modifier ? Qt::white : dark,
                  Qt::AlignCenter, !light || modifier);
        const bool sub = *legend.alpha;
        lettering(p, {5, h * .52, w - (sub ? 23 : 10), h * .37}, QString::fromUtf8(legend.shifted),
                  14, blue, Qt::AlignVCenter | (i < 0 ? Qt::AlignHCenter : Qt::AlignLeft), true);
        if (sub)
            lettering(p, {w - 22, h * .52, 16, h * .37}, QString::fromUtf8(legend.alpha), 14, red,
                      Qt::AlignRight | Qt::AlignVCenter);
    }

  private:
    int rotation_{};
    int index_;
    bool pressed_{};
};

class Faceplate final : public QWidget {
  public:
    explicit Faceplate(QWidget* parent) : QWidget(parent), lcd(new Lcd(this)) {
        setMinimumSize(262, 360);
    }
    Lcd* lcd;
    std::array<CalculatorKey*, 51> keys{};
    bool compact{}, split{};
    int rotation{};
    void arrange() {
        const double top = split ? 464. : 0.;
        const double extent = 1224. - top;
        const bool sideways = rotation % 180;
        const double scale = std::min(((sideways ? height() : width()) - 12) / 600.,
                                      ((sideways ? width() : height()) - 18) / extent);
        transform = QTransform::fromTranslate(width() / 2., height() / 2.);
        transform.rotate(rotation);
        transform.scale(scale, scale);
        transform.translate(-300., -top - extent / 2.);
        lcd->rotation = rotation;
        lcd->setVisible(!split);
        lcd->setGeometry(compact ? rect() : transform.mapRect(QRectF(62, 107, 476, 282)).toRect());
        lcd->update();
        for (auto* b : keys)
            if (b) {
                b->setVisible(!compact);
                b->arrange(transform, rotation);
            }
        update();
    }

  protected:
    void resizeEvent(QResizeEvent*) override {
        arrange();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), palette().window());
        if (compact)
            return;
        p.setRenderHint(QPainter::Antialiasing);
        p.setTransform(transform);
        if (split)
            p.setClipRect(QRectF(-3, 464, 606, 770));
        p.setPen(Qt::NoPen);
        QLinearGradient rim(0, 0, 600, 0);
        rim.setColorAt(0, QColor("#68686c"));
        rim.setColorAt(.024, QColor("#c7c7c9"));
        rim.setColorAt(.28, QColor("#e1dfda"));
        rim.setColorAt(.74, QColor("#cbc9c7"));
        rim.setColorAt(.975, QColor("#a3a3a4"));
        rim.setColorAt(1, QColor("#57585b"));
        p.setBrush(QColor(0, 0, 0, 45));
        p.drawRoundedRect(QRectF(0, 4, 600, 1222), 43, 43);
        p.setBrush(rim);
        p.drawRoundedRect(QRectF(0, 0, 600, 1223), 39, 39);
        QLinearGradient body(0, 0, 0, 1220);
        body.setColorAt(0, QColor("#eceae6"));
        body.setColorAt(.36, QColor("#e0deda"));
        body.setColorAt(.38, QColor("#cac8c7"));
        body.setColorAt(.396, QColor("#f3f1ec"));
        body.setColorAt(.61, QColor("#e8e6e0"));
        body.setColorAt(.92, QColor("#dddbd6"));
        body.setColorAt(.975, QColor("#edeae6"));
        body.setColorAt(1, QColor("#b9b7b7"));
        p.setPen(QPen(QColor("#898788"), 1.8));
        p.setBrush(body);
        p.drawRoundedRect(QRectF(15, 13, 570, 1199), 30, 30);
        lettering(p, {60, 19, 347, 36}, "HP 39gII", 29, QColor("#35343b"),
                  Qt::AlignLeft | Qt::AlignVCenter);
        lettering(p, {60, 51, 417, 35}, "Graphing Calculator", 29, QColor("#35343b"),
                  Qt::AlignLeft | Qt::AlignVCenter);
        QLinearGradient glass(0, 97, 0, 397);
        glass.setColorAt(0, QColor("#89898c"));
        glass.setColorAt(.03, QColor("#242427"));
        glass.setColorAt(.93, QColor("#444446"));
        glass.setColorAt(1, QColor("#ffffff"));
        p.setPen(Qt::NoPen);
        p.setBrush(glass);
        p.drawRoundedRect(QRectF(55, 98, 490, 300), 18, 18);
        p.translate(426, 629);
        p.setBrush(QColor("#484849"));
        p.drawEllipse(QPointF(0, 1), 78, 78);
        QConicalGradient metal(0, 0, 37);
        for (int i = 0; i <= 8; ++i)
            metal.setColorAt(i / 8., i % 2 ? QColor("#606062") : QColor("#ffffff"));
        p.setBrush(metal);
        p.drawEllipse(QPointF(0, 0), 74, 74);
        QPainterPath hub;
        hub.moveTo(-16, -73);
        for (int i = 0; i < 4; i++) {
            QPainterPath part;
            part.moveTo(-16, -73);
            part.lineTo(16, -73);
            part.quadTo(15, -16, 73, -16);
            hub.connectPath(QTransform().rotate(90 * i).map(part));
        }
        hub.closeSubpath();
        p.setPen(QPen(QColor("#818185"), 1.6));
        QLinearGradient cross(-50, -60, 65, 78);
        cross.setColorAt(0, QColor("#f7f6f3"));
        cross.setColorAt(.45, QColor("#bebdc1"));
        cross.setColorAt(.69, QColor("#e1e0dd"));
        cross.setColorAt(1, QColor("#99999c"));
        cross.setColorAt(.18, QColor("#828181"));
        cross.setColorAt(.78, QColor("#d9d9d7"));
        p.setBrush(cross);
        p.drawPath(hub);
        p.setBrush(QColor("#67686a"));
        p.drawEllipse(QPointF(0, 0), 4, 4);
    }

  private:
    QTransform transform;
};
} // namespace aspem::desktop
