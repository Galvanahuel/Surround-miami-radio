// Surround Test - el log del cliente de YouTube va a log.txt, con lg().
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace yt::log
{
void line(const char *format, ...) __attribute__((format(printf, 1, 2)));
}
