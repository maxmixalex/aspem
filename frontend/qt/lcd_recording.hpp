// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QImage>
#include <vector>
#include <stdexcept>

namespace aspem::desktop {
// Preserve the exact 8-bit LCD indices. Local palettes allow the user to
// change the LCD tint while recording. Delays are in hundredths of a second.
class LcdRecording {
    std::vector<uint8_t> stream_{'G', 'I', 'F',  '8',  '9', 'a', 0,   1,   128, 0,   0x70,
                                 0,   0,   0x21, 0xff, 11,  'N', 'E', 'T', 'S', 'C', 'A',
                                 'P', 'E', '2',  '.',  '0', 3,   1,   0,   0,   0};
    QImage previous_;
    size_t delay_offset_{};
    void byte(unsigned value) {
        stream_.push_back(static_cast<uint8_t>(value));
    }
    void word(unsigned value) {
        byte(value);
        byte(value >> 8);
    }

  public:
    bool full() const {
        return stream_.size() >= 64 * 1024 * 1024;
    }
    void append(const QImage& image, unsigned delay) {
        if (full() || !delay || delay > 65535 || image.format() != QImage::Format_Indexed8 ||
            image.size() != QSize(256, 128) || image.colorCount() != 256)
            throw std::invalid_argument("Invalid LCD recording frame");
        if (delay_offset_ && previous_ == image && previous_.colorTable() == image.colorTable()) {
            const unsigned sum = stream_[delay_offset_] + 256u * stream_[delay_offset_ + 1] + delay;
            if (sum <= 65535) {
                stream_[delay_offset_] = uint8_t(sum);
                stream_[delay_offset_ + 1] = uint8_t(sum >> 8);
                return;
            }
        }
        previous_ = image;
        stream_.insert(stream_.end(), {0x21, 0xf9, 4, 4});
        delay_offset_ = stream_.size();
        word(delay);
        stream_.insert(stream_.end(), {0, 0, 0x2c, 0, 0, 0, 0, 0, 1, 128, 0, 0x87});
        for (auto rgb : image.colorTable()) {
            byte(qRed(rgb));
            byte(qGreen(rgb));
            byte(qBlue(rgb));
        }
        // A GIF clear code every 250 literals keeps codes at nine bits.
        byte(8);
        std::vector<uint8_t> codes;
        codes.reserve(38000);
        unsigned bits = 0, count = 0;
        auto send = [&](unsigned code) {
            bits |= code << count;
            count += 9;
            while (count >= 8) {
                codes.push_back(uint8_t(bits));
                bits >>= 8;
                count -= 8;
            }
        };
        for (int y = 0; y < 128; ++y) {
            const auto* row = image.constScanLine(y);
            for (int x = 0; x < 256; ++x) {
                if ((y * 256 + x) % 250 == 0)
                    send(256);
                send(row[x]);
            }
        }
        send(257);
        if (count)
            codes.push_back(uint8_t(bits));
        for (size_t offset = 0; offset < codes.size(); offset += 255) {
            const auto n = std::min<size_t>(255, codes.size() - offset);
            byte(unsigned(n));
            stream_.insert(stream_.end(), codes.data() + offset, codes.data() + offset + n);
        }
        byte(0);
    }
    std::vector<uint8_t> finish() && {
        byte(0x3b);
        return std::move(stream_);
    }
};
} // namespace aspem::desktop
