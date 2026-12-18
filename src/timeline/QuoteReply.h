// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

namespace timeline {

/// Markdown block that "Reply with quote" puts at the start of the composer:
/// the fragment trimmed, every line prefixed with "> " (a blank line becomes a
/// bare ">" so the quote stays one blockquote across paragraphs), followed by
/// an empty line that separates the quote from the reply text. Returns an
/// empty string for a blank fragment.
QString
quoteReplyMarkdown(const QString &fragment);

} // namespace timeline
