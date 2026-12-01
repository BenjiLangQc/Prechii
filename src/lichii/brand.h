// SPDX-FileCopyrightText: Copyright 2026 Prechii contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <QTranslator>
#include <QUrl>

namespace Brand {

/// The name the UI shows. Upstream's strings say Lichii; Translator swaps it in.
inline constexpr char Name[] = "Prechii";

/// Where Prechii's bug and compatibility reports go, in place of Lichii's server
inline constexpr char IssuesUrl[] = "https://github.com/BenjiLangQc/Prechii/issues";

/// Puts Name in place of Lichii in the UI strings, over the language translation when there is
/// one, so upstream's strings need no edits. Strings that already name Prechii (credits) and
/// Lichii's own mod catalog keep Lichii.
class Translator final : public QTranslator {
public:
    explicit Translator(const QTranslator* language_) : language{language_} {}

    QString translate(const char* context, const char* source_text,
                      const char* disambiguation = nullptr, int n = -1) const override;
    bool isEmpty() const override {
        return false;
    }

private:
    const QTranslator* language;
};

/// Replaces Lichii outside the translator, for strings shown without tr()
QString Apply(QString text);

/// A new issue on IssuesUrl with the title and body filled in for the reporter to review
QUrl NewIssue(const QString& title, const QString& body);

/// The build line for reports: name, version and commit
QString BuildLine();

} // namespace Brand
