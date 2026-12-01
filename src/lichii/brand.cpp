// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>

#include <QRegularExpression>

#include "lichii/brand.h"

namespace Brand {

QString Apply(QString text) {
    static const QRegularExpression lichii{
        QStringLiteral(R"(\bLichii\b(?!\s+(?:maintainers|catalog)\b))")};
    if (text.contains(QLatin1StringView{Name})) {
        return text;
    }
    return text.replace(lichii, QString::fromLatin1(Name));
}

QString Translator::translate(const char* context, const char* source_text,
                              const char* disambiguation, int n) const {
    if (source_text == nullptr || std::strstr(source_text, "Lichii") == nullptr) {
        return {};
    }
    QString text;
    if (language != nullptr && !language->isEmpty()) {
        text = language->translate(context, source_text, disambiguation, n);
    }
    if (text.isEmpty()) {
        text = QString::fromUtf8(source_text);
    }
    return Apply(std::move(text));
}

} // namespace Brand
