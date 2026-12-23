/*
 * Surround Test - envoltura en C del cliente de elevacion de la plantilla.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * El cliente (elevation.cpp, de ps5-native-app-boilerplate
 * examples/sandbox-elevation) le pasa lapy.elf al elfldr local (puerto 9021)
 * para que la app pueda listar carpetas. OliSe Player lo usa igual
 * (src/main.cpp) cuando etaHEN no responde al pedido de jailbreak.
 */
#include "elevation.hpp"
#include "elevate_c.h"

extern "C" int surround_elevate(const char *helper_path, const char **how)
{
    const elevation::Status st = elevation::request(elevation::Capability::filesystem, helper_path);
    if (how)
        *how = elevation::path();
    return static_cast<int>(st);
}
