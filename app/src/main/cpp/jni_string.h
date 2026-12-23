// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <jni.h>

#include <cstdint>
#include <string>
#include <string_view>

// The strings of JNI are in its own kind of UTF-8, where a character over U+FFFF takes six bytes. A file whose name has
// an emoji isn't found by such a path, and NewStringUTF can't take the real one.
namespace emucorer::jni {

inline std::string Utf16ToUtf8(std::u16string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {
        uint32_t c = text[i];
        if (c >= 0xD800 && c < 0xE000) {
            const bool pair = c < 0xDC00 && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000;
            c = pair ? 0x10000 + ((c - 0xD800) << 10) + (text[++i] - 0xDC00u) : 0xFFFD;
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// What isn't UTF-8 becomes U+FFFD.
inline std::u16string Utf8ToUtf16(std::string_view text) {
    std::u16string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const uint8_t first = static_cast<uint8_t>(text[i++]);
        const int more = first < 0x80 ? 0 : (first >> 5) == 6 ? 1 : (first >> 4) == 14 ? 2 : (first >> 3) == 30 ? 3 : -1;
        if (more < 0) {
            out += u'\uFFFD';
            continue;
        }
        uint32_t c = more == 0 ? first : first & (0x3Fu >> more);
        int read = 0;
        while (read < more && i < text.size() && (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80) {
            c = (c << 6) | (static_cast<uint8_t>(text[i++]) & 0x3F);
            read++;
        }
        static constexpr uint32_t kSmallest[] = {0, 0x80, 0x800, 0x10000};
        if (read != more || c < kSmallest[more] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) {
            out += u'\uFFFD';
        } else if (c >= 0x10000) {
            out += static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10));
            out += static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
        } else {
            out += static_cast<char16_t>(c);
        }
    }
    return out;
}

// Empty for a null reference.
inline std::string ToString(JNIEnv* env, jstring value) {
    if (value == nullptr) return {};
    std::u16string text(static_cast<size_t>(env->GetStringLength(value)), u'\0');
    env->GetStringRegion(value, 0, static_cast<jsize>(text.size()), reinterpret_cast<jchar*>(text.data()));
    return Utf16ToUtf8(text);
}

inline jstring NewString(JNIEnv* env, std::string_view value) {
    const std::u16string text = Utf8ToUtf16(value);
    return env->NewString(reinterpret_cast<const jchar*>(text.data()), static_cast<jsize>(text.size()));
}

}  // namespace emucorer::jni
