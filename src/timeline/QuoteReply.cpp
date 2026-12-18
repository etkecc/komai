// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "timeline/QuoteReply.h"

#include <QStringList>

namespace timeline {

QString
quoteReplyMarkdown(const QString &fragment)
{
    QString text = fragment;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
    text = text.trimmed();
    if (text.isEmpty())
        return {};

    QStringList lines = text.split(u'\n');
    for (QString &line : lines) {
        // Trailing whitespace is invisible in the quote and would only turn
        // into Markdown hard line breaks.
        while (!line.isEmpty() && line.back().isSpace())
            line.chop(1);
        line = line.isEmpty() ? QStringLiteral(">") : QStringLiteral("> ") + line;
    }
    return lines.join(u'\n') + QStringLiteral("\n\n");
}

} // namespace timeline
