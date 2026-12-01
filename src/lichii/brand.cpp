// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>

#include <QRegularExpression>
#include <QUrlQuery>

#include "common/scm_rev.h"
#include "lichii/brand.h"

namespace Brand {

QString Apply(QString text) {
    static const QRegularExpression lichii{QStringLiteral(R"(\bLichii\b(?!\s+catalog\b))")};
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

QUrl NewIssue(const QString& title, const QString& body) {
    // GitHub refuses new-issue links much past 8 KB
    constexpr qsizetype MaxBody = 6000;
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("title"), title);
    query.addQueryItem(QStringLiteral("body"), body.size() > MaxBody
                                                   ? body.left(MaxBody) + QStringLiteral("\n…")
                                                   : body);
    QUrl url{QString::fromLatin1(IssuesUrl) + QStringLiteral("/new")};
    url.setQuery(query);
    return url;
}

QString BuildLine() {
    return QStringLiteral("%1 %2 (%3)")
        .arg(QString::fromLatin1(Name), QString::fromUtf8(Common::g_build_version),
             QString::fromUtf8(Common::g_scm_rev).left(12));
}

} // namespace Brand
