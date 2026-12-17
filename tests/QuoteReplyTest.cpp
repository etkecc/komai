// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

// "Reply with quote" puts the selected fragment at the start of the composer
// as a Markdown quote: the fragment trimmed, every line prefixed with "> ",
// then an empty line before the reply text. A blank fragment quotes nothing.

#include <iostream>
#include <string_view>

#include <QString>

#include "timeline/QuoteReply.h"

namespace {

struct Case
{
    std::string_view name;
    QString fragment;
    QString expected;
};

} // namespace

int
main()
{
    const Case cases[] = {
      {"single line", QStringLiteral("hello world"), QStringLiteral("> hello world\n\n")},
      {"surrounding whitespace is trimmed",
       QStringLiteral("  \n hello \n\n"),
       QStringLiteral("> hello\n\n")},
      {"every line is prefixed",
       QStringLiteral("first\nsecond"),
       QStringLiteral("> first\n> second\n\n")},
      {"blank line inside keeps one blockquote",
       QStringLiteral("para one\n\npara two"),
       QStringLiteral("> para one\n>\n> para two\n\n")},
      {"trailing spaces of a line are dropped",
       QStringLiteral("first   \nsecond"),
       QStringLiteral("> first\n> second\n\n")},
      {"leading indentation of inner lines is kept",
       QStringLiteral("list:\n  - item"),
       QStringLiteral("> list:\n>   - item\n\n")},
      {"CRLF line endings", QStringLiteral("a\r\nb"), QStringLiteral("> a\n> b\n\n")},
      {"blank fragment", QStringLiteral(" \n\t "), QString()},
      {"empty fragment", QString(), QString()},
    };

    bool ok = true;
    for (const auto &c : cases) {
        const QString actual = timeline::quoteReplyMarkdown(c.fragment);
        if (actual != c.expected) {
            std::cerr << "FAILED: " << c.name << ": got \"" << actual.toStdString()
                      << "\", expected \"" << c.expected.toStdString() << "\"\n";
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
