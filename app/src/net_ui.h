/* Surround Test - la pagina "En linea": YouTube y radios de internet.
 *
 * Parte de main.c (usa su texto, sus colores y su configuracion). La busqueda
 * corre en net/search.cpp y la reproduccion en stream.c: aca solo se pide y se
 * muestra. El celular (phone.c) entra por las mismas funciones que el mando. */
#pragma once

#define NV_MAX_FAVS OL_MAX_RESULTS

/* Menu de entrada. 'text' vacio = se pide con el teclado. */
enum { NV_FAVS = -1 };
static const struct { const char *name; int what; const char *text; } k_nv_menu[] = {
    { "Buscar en YouTube",            Q_YOUTUBE,       NULL },
    { "Buscar radios por nombre",     Q_RADIO_NAME,    NULL },
    { "Abrir un enlace (video, lista de YouTube, radio o archivo)", Q_LINK, NULL },
    { "Favoritos",                    NV_FAVS,         "" },
    { "Radios: las más escuchadas",   Q_RADIO_TOP,     "" },
    { "Radios de Argentina",          Q_RADIO_COUNTRY, "AR" },
    { "Radios de España",             Q_RADIO_COUNTRY, "ES" },
    { "Radios de México",             Q_RADIO_COUNTRY, "MX" },
    { "Radios de rock",               Q_RADIO_TAG,     "rock" },
    { "Radios de pop",                Q_RADIO_TAG,     "pop" },
    { "Radios de los 80",             Q_RADIO_TAG,     "80s" },
    { "Radios de jazz",               Q_RADIO_TAG,     "jazz" },
    { "Radios de música clásica",     Q_RADIO_TAG,     "classical" },
    { "Radios de electrónica",        Q_RADIO_TAG,     "electronic" },
    { "Radios de metal",              Q_RADIO_TAG,     "metal" },
    { "Radios de noticias",           Q_RADIO_TAG,     "news" },
};
#define NV_MENU_N ((int)(sizeof k_nv_menu / sizeof k_nv_menu[0]))

static int          nv_list;            /* 0 = el menu; 1 = una lista */
static int          nv_is_favs;         /* la lista que se ve son los favoritos */
static ol_item_t   *nv_items;           /* lo que se ve */
static int          nv_n, nv_sel, nv_scroll;
static ol_search_t  nv_s;               /* la ultima busqueda */
static unsigned     nv_view_gen = 1;    /* cambia con lo que se ve: para el celular */
static ol_item_t   *nv_favs;
static int          nv_nfavs;
static ol_item_t   *nv_q;               /* lo que se esta reproduciendo, en orden */
static int          nv_qn, nv_qpos;
static unsigned     nv_done_gen;        /* pedido cuyo final ya se atendio */
static int          nv_errs;            /* fallas seguidas */
static char         nv_phone[64];

/* ------------------------------------------------------------- teclado */

static int  kb_on, kb_what, kb_r, kb_c, kb_shift;
static char kb_text[400];
static const char *const k_kb[2][5][11] = {
    { { "1","2","3","4","5","6","7","8","9","0","-" },
      { "q","w","e","r","t","y","u","i","o","p","_" },
      { "a","s","d","f","g","h","j","k","l","ñ","." },
      { "z","x","c","v","b","n","m",",","'","/",":" },
      { "á","é","í","ó","ú","ü","?","=","&","%","#" } },
    { { "1","2","3","4","5","6","7","8","9","0","-" },
      { "Q","W","E","R","T","Y","U","I","O","P","_" },
      { "A","S","D","F","G","H","J","K","L","Ñ","." },
      { "Z","X","C","V","B","N","M",",","'","/",":" },
      { "Á","É","Í","Ó","Ú","Ü","!","+","@","~","$" } },
};

static void kb_open(int what) {
    kb_on = 1;
    kb_what = what;
    kb_r = 1, kb_c = 0;
    kb_shift = 0;
    kb_text[0] = 0;
}

static void kb_del(void) {
    size_t n = strlen(kb_text);
    while (n && ((unsigned char)kb_text[n - 1] & 0xC0) == 0x80) n--;
    if (n) n--;
    kb_text[n] = 0;
}

static void kb_add(const char *s) {
    if (strlen(kb_text) + strlen(s) < sizeof kb_text) strcat(kb_text, s);
}

/* ------------------------------------------------------------ favoritos */

static int nv_find_fav(const ol_item_t *it) {
    for (int i = 0; i < nv_nfavs; i++)
        if (nv_favs[i].kind == it->kind && !strcmp(nv_favs[i].ref, it->ref)) return i;
    return -1;
}

static void nv_publish(void) {
    static unsigned char fav[OL_MAX_RESULTS];
    for (int i = 0; i < nv_n; i++) fav[i] = nv_find_fav(&nv_items[i]) >= 0;
    phone_list_t l;
    memset(&l, 0, sizeof l);
    l.gen = ++nv_view_gen;
    l.n = nv_n;
    l.items = nv_items;
    l.fav = fav;
    if (nv_is_favs) {
        snprintf(l.heading, sizeof l.heading, "Favoritos");
        if (!nv_n) snprintf(l.err, sizeof l.err, "Todavía no hay favoritos.");
    } else {
        l.busy = nv_s.busy;
        snprintf(l.heading, sizeof l.heading, "%s", nv_s.heading);
        snprintf(l.err, sizeof l.err, "%s", nv_s.err);
    }
    phone_publish(&l);
}

/* favoritos.txt: tipo, direccion, titulo y detalle, separados por tabulaciones. */
static void nv_favs_path(char *p, size_t n) { snprintf(p, n, "%s/favoritos.txt", g_data_dir); }

static void nv_favs_load(void) {
    char path[128], line[1100];
    nv_favs_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (nv_nfavs < NV_MAX_FAVS && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *ref = strchr(line, '\t'), *title = ref ? strchr(ref + 1, '\t') : NULL, *sub = title ? strchr(title + 1, '\t') : NULL;
        if (line[0] == '#' || !title) continue;
        *ref++ = 0, *title++ = 0;
        if (sub) *sub++ = 0;
        ol_item_t it;
        memset(&it, 0, sizeof it);
        it.kind = atoi(line);
        if (it.kind < OL_YOUTUBE || it.kind > OL_URL || strlen(ref) >= sizeof it.ref) continue;
        snprintf(it.ref, sizeof it.ref, "%s", ref);
        snprintf(it.title, sizeof it.title, "%.159s", title);
        snprintf(it.sub, sizeof it.sub, "%.95s", sub ? sub : "");
        if (nv_find_fav(&it) < 0) nv_favs[nv_nfavs++] = it;
    }
    fclose(f);
    lg("favoritos: %d", nv_nfavs);
}

static int nv_favs_save(void) {
    char path[128];
    nv_favs_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) { lg("no se pudo escribir %s: %d", path, errno); return -1; }
    fprintf(f, "# Surround Test: favoritos (1 YouTube, 2 radio, 3 enlace), direccion, titulo y detalle\n");
    for (int i = 0; i < nv_nfavs; i++)
        fprintf(f, "%d\t%s\t%s\t%s\n", nv_favs[i].kind, nv_favs[i].ref, nv_favs[i].title, nv_favs[i].sub);
    return fclose(f);
}

static void nv_toggle_fav(int i) {
    if (i < 0 || i >= nv_n) return;
    const ol_item_t it = nv_items[i];
    const int k = nv_find_fav(&it);
    if (k >= 0) {
        memmove(&nv_favs[k], &nv_favs[k + 1], sizeof *nv_favs * (size_t)(nv_nfavs - k - 1));
        nv_nfavs--;
    } else if (nv_nfavs >= NV_MAX_FAVS) {
        toast("La lista de favoritos está llena");
        return;
    } else nv_favs[nv_nfavs++] = it;
    toast(nv_favs_save() != 0 ? "No se pudo guardar favoritos.txt" : k >= 0 ? "Quitado de favoritos" : "Agregado a favoritos");
    if (nv_is_favs) {
        memcpy(nv_items, nv_favs, sizeof *nv_favs * (size_t)nv_nfavs);
        nv_n = nv_nfavs;
    }
    nv_publish();
}

/* --------------------------------------------------------- reproduccion */

static void nv_start(int pos) {
    nv_qpos = pos;
    C.tone_auto = 0; C.tone_phys = -1;      /* que la prueba no tape la musica */
    au_set_cfg(&C);
    st_play(&nv_q[pos]);
    au_play_online();
}

static void nv_play(int i) {
    if (i < 0 || i >= nv_n) return;
    memcpy(nv_q, nv_items, sizeof *nv_q * (size_t)nv_n);
    nv_qn = nv_n;
    nv_errs = 0;
    nv_start(i);
}

static void nv_step(int d) {
    if (nv_qn) nv_start((nv_qpos + nv_qn + d) % nv_qn);
}

/* Lo que suene, de la red o del disco. */
static int  play_online(void)   { au_status_t s; au_get_status(&s); return s.online; }
static void play_stop(void)     { st_stop(); au_stop(); }
static void play_local(int i)   { st_stop(); au_play(i); }
static void play_step(int d)    { if (play_online()) { nv_errs = 0; nv_step(d); } else au_next(d); }

static void nv_open_favs(void) {
    nv_list = nv_is_favs = 1;
    memcpy(nv_items, nv_favs, sizeof *nv_favs * (size_t)nv_nfavs);
    nv_n = nv_nfavs;
    nv_sel = nv_scroll = 0;
    nv_publish();
}

static void nv_search(int what, const char *text) {
    static const char *const names[] = { "YouTube", "Radios", "Radios de", "Radios de", "Radios más escuchadas", "Enlace" };
    char h[128];
    if (what < Q_YOUTUBE || what > Q_LINK) return;
    if (what == Q_RADIO_TOP) snprintf(h, sizeof h, "%s", names[what]);
    else snprintf(h, sizeof h, "%s: %.90s", names[what], text);
    for (int i = 0; i < NV_MENU_N; i++)
        if (k_nv_menu[i].text && k_nv_menu[i].what == what && !strcmp(k_nv_menu[i].text, text))
            snprintf(h, sizeof h, "%s", k_nv_menu[i].name);
    nv_is_favs = 0;
    nv_list = 1;
    nv_sel = nv_scroll = 0;
    ol_search(what, text, h);
}

/* En el bucle principal: resultados, final de pista y pedidos del celular. */
static void nv_poll(void) {
    ol_search_t s;
    ol_results(&s, NULL, 0);
    if (s.gen != nv_s.gen) {
        if (nv_is_favs) nv_s = s;
        else {
            ol_results(&nv_s, nv_items, OL_MAX_RESULTS);
            nv_n = nv_s.n;
            nv_publish();
            if (nv_s.direct && nv_n == 1) nv_play(0);
        }
    }

    phone_cmd_t c;
    while (phone_poll(&c)) {
        const int fresh = c.gen == nv_view_gen;     /* el celular veia esta misma lista */
        lg("celular: pedido %d (%d)", c.op, c.a);
        switch (c.op) {
            case PH_SEARCH: if (c.text[0]) nv_search(c.a, c.text); break;
            case PH_FAVS:   nv_open_favs(); break;
            case PH_PLAY:   if (fresh) nv_play(c.a); break;
            case PH_FAV:    if (fresh) nv_toggle_fav(c.a); break;
            case PH_STOP:   play_stop(); break;
            case PH_STEP:   play_step(c.a < 0 ? -1 : 1); break;
            case PH_VOL:    C.master = (float)clampi(c.a, 0, 100) / 100.0f; break;
            case PH_MIX:    C.mix_mode = clampi(c.a, 0, MIX_COUNT - 1); break;
            case PH_PAD:    C.pad_mode = clampi(c.a, 0, PAD_COUNT - 1); break;
        }
        if (c.op >= PH_VOL) au_set_cfg(&C);
    }

    static st_status_t st;
    st_get(&st);
    if (st.state == ST_PLAYING && st.pos_s > 5) nv_errs = 0;
    /* un enlace suelto no trae titulo: lo dice YouTube al abrirlo */
    if (st.now[0] && nv_n == 1 && !nv_items[0].title[0] && !strcmp(nv_items[0].ref, st.item.ref)) {
        snprintf(nv_items[0].title, sizeof nv_items[0].title, "%s", st.now);
        nv_publish();
    }
    if ((st.state != ST_ENDED && st.state != ST_ERROR) || st.gen == nv_done_gen) return;
    nv_done_gen = st.gen;
    const int more = nv_qpos + 1 < nv_qn;
    if (st.state == ST_ENDED) {
        if (more) nv_start(nv_qpos + 1);
        else play_stop();
        return;
    }
    toast(st.err);
    /* Un video que no abre no corta la lista; una radio se queda con su error, y
     * si YouTube freno la conexion insistir con los demas lo empeora. */
    if (st.item.kind == OL_YOUTUBE && more && strcmp(st.err, OL_BLOCKED) != 0 && ++nv_errs < 3) nv_start(nv_qpos + 1);
}

/* --------------------------------------------------------------- botones */

static void kb_button(int b) {
    switch (b) {
        case B_UP:    kb_r = (kb_r + 4) % 5; return;
        case B_DOWN:  kb_r = (kb_r + 1) % 5; return;
        case B_LEFT:  kb_c = (kb_c + 10) % 11; return;
        case B_RIGHT: kb_c = (kb_c + 1) % 11; return;
        case B_CROSS:    kb_add(k_kb[kb_shift][kb_r][kb_c]); return;
        case B_SQUARE:   kb_del(); return;
        case B_TRIANGLE: kb_add(" "); return;
        case B_L1: case B_R1: kb_shift = !kb_shift; return;
        case B_CIRCLE:   kb_on = 0; return;
        case B_OPTIONS:
            kb_on = 0;
            if (kb_text[strspn(kb_text, " ")]) nv_search(kb_what, kb_text);
            return;
    }
}

static void nv_button(int b) {
    const int rows = nv_list ? nv_n : NV_MENU_N;
    int *sel = nv_list ? &nv_sel : &g_sel[PG_NET];
    switch (b) {
        case B_UP:   if (rows) *sel = (*sel + rows - 1) % rows; return;
        case B_DOWN: if (rows) *sel = (*sel + 1) % rows; return;
        case B_L2:   play_step(-1); return;
        case B_R2:   play_step(+1); return;
        case B_SQUARE: play_stop(); return;
        case B_TRIANGLE: if (nv_list) nv_toggle_fav(*sel); return;
        case B_CIRCLE: nv_list = 0; return;
        case B_CROSS:
            if (nv_list) nv_play(*sel);
            else if (k_nv_menu[*sel].what == NV_FAVS) nv_open_favs();
            else if (!k_nv_menu[*sel].text) kb_open(k_nv_menu[*sel].what);
            else nv_search(k_nv_menu[*sel].what, k_nv_menu[*sel].text);
            return;
    }
}

/* ---------------------------------------------------------------- dibujo */

/* La letra de la app llega a U+00FF: los signos comunes que quedan afuera se
 * cambian por uno parecido, y los emojis se sacan. */
static const char *nv_show(const char *s, int max) {
    static char ring[8][320];
    static int at;
    char *out = ring[at = (at + 1) % 8];
    size_t w = 0;
    int n = 0;
    while (*s && w + 3 < sizeof ring[0] && n < max) {
        const unsigned char *u = (const unsigned char *)s;
        const int len = u[0] < 0x80 ? 1 : (u[0] & 0xE0) == 0xC0 ? 2 : (u[0] & 0xF0) == 0xE0 ? 3 : (u[0] & 0xF8) == 0xF0 ? 4 : 1;
        int ok = 1;
        for (int i = 1; i < len; i++) if ((u[i] & 0xC0) != 0x80) ok = 0;
        if (!ok) { s++; continue; }
        if (len < 3) { memcpy(out + w, s, (size_t)len); w += (size_t)len; n++; s += len; continue; }
        s += len;
        const int cp = len == 3 ? (u[0] & 15) << 12 | (u[1] & 63) << 6 | (u[2] & 63) : 0x10000;
        char c = '?';
        if (cp >= 0xFF01 && cp <= 0xFF5E) c = (char)(cp - 0xFF01 + '!');
        else if (cp >= 0x2010 && cp <= 0x2015) c = '-';
        else if (cp == 0x2018 || cp == 0x2019) c = '\'';
        else if (cp == 0x201C || cp == 0x201D) c = '"';
        else if (cp == 0x2022) c = '*';
        else if (cp == 0x2026) c = '.';
        else if (cp >= 0x10000 || (cp >= 0x2000 && cp < 0x3000) || (cp >= 0xFE00 && cp < 0xFE10)) continue;
        out[w++] = c;
        n++;
    }
    out[w] = 0;
    return out;
}

static void nv_time(char *b, size_t n, double s) {
    const int t = (int)s;
    if (t >= 3600) snprintf(b, n, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else snprintf(b, n, "%d:%02d", t / 60, t % 60);
}

/* Lo que suena, en dos lineas. */
static void nv_draw_now(int y) {
    static st_status_t st;
    st_get(&st);
    if (st.state == ST_IDLE) {
        text(40, y, SMALL, C_DIM, "Nada sonando en línea.");
        return;
    }
    const char *title = st.now[0] && (st.item.kind != OL_YOUTUBE || !st.item.title[0]) ? st.now : st.item.title;
    const rgb_t col = st.state == ST_ERROR ? C_RED : st.state == ST_PLAYING ? C_GREEN : C_YELLOW;
    textf(40, y, SMALL, col, "%s: %s", st_state_name(st.state), nv_show(st.state == ST_ERROR ? st.err : title[0] ? title : st.item.ref, 95));
    char pos[16], len[16];
    nv_time(pos, sizeof pos, st.pos_s);
    nv_time(len, sizeof len, st.len_s);
    textf(40, y + 24, SMALL, C_DIM, "%s%s%s%s%s  ·  %s%s%s  ·  adelantado %.0f s  ·  cortes %u",
          title == st.now ? nv_show(st.item.title, 40) : "", title == st.now && st.item.title[0] ? "  ·  " : "",
          st.what, st.what[0] ? "  ·  " : "", st.info, pos, st.len_s > 0 ? " / " : "", st.len_s > 0 ? len : "",
          st.buffer_s, st.cuts);
}

static void nv_draw_keyboard(void) {
    static const char *const ask[] = { "Buscar en YouTube", "Nombre de la radio", "", "", "", "Enlace (es más fácil desde el celular)" };
    int y = LIST_Y + 50;
    text(40, y, BODY, C_ACCENT, ask[kb_what]);
    y += LINE + 10;
    rect(40, y - 8, SCR_W - 80, 46, C_PANEL);
    const int n = utf8_len(kb_text);
    const char *tail = kb_text;
    for (int k = n; k > 72; k--) utf8_next(&tail);
    textf(56, y + 2, BODY, C_TEXT, "%s_", tail);
    y += 64;
    for (int r = 0; r < 5; r++, y += 58)
        for (int c = 0; c < 11; c++) {
            const int sel = r == kb_r && c == kb_c, x = 40 + c * 100;
            rect(x, y, 92, 50, sel ? C_ACCENT : C_PANEL);
            text(x + 34, y + 13, BODY, sel ? C_BG : C_TEXT, k_kb[kb_shift][r][c]);
        }
    int hy = LIST_Y + 160;
    static const char *const help[] = { "X         escribir", "Cuadrado  borrar", "Triángulo espacio", "L1 / R1   mayúsculas", "Options   buscar", "Círculo   cancelar" };
    for (int i = 0; i < 6; i++, hy += 36) text(1190, hy, SMALL, C_DIM, help[i]);
}

static void draw_page_net(void) {
    nv_draw_now(LIST_Y - 12);
    if (kb_on) { nv_draw_keyboard(); return; }
    const int vis = LIST_ROWS - 3;
    int y = LIST_Y + 48;
    if (!nv_list) {
        if (nv_phone[0]) textf(40, y, SMALL, C_YELLOW, "Desde el celular, en la misma red: %s", nv_phone);
        else text(40, y, SMALL, C_DIM, "Elegí qué escuchar.");
        y += 30;
        keep_visible(PG_NET, NV_MENU_N, vis);
        for (int i = g_scroll[PG_NET]; i < NV_MENU_N && i < g_scroll[PG_NET] + vis; i++, y += LINE) {
            const int sel = g_sel[PG_NET] == i;
            row_bg(i, y, sel);
            text(56, y, BODY, sel ? C_ACCENT : C_TEXT, k_nv_menu[i].name);
            if (k_nv_menu[i].what == NV_FAVS) textf(SCR_W - 200, y + 4, SMALL, C_DIM, "%d", nv_nfavs);
        }
        return;
    }
    textf(40, y, SMALL, C_DIM, "%s", nv_is_favs ? "Favoritos" : nv_show(nv_s.heading, 90));
    if (nv_n) textf(SCR_W - 260, y, SMALL, C_DIM, "%d de %d", nv_sel + 1, nv_n);
    y += 30;
    if (!nv_n) {
        const int busy = !nv_is_favs && nv_s.busy;
        text(56, y + 10, BODY, busy ? C_YELLOW : C_TEXT, busy ? "Buscando..." : nv_is_favs ? "Todavía no hay favoritos: triángulo en una lista los agrega."
                                                                         : nv_show(nv_s.err, 74));
        return;
    }
    if (nv_sel >= nv_n) nv_sel = nv_n - 1;
    if (nv_sel < nv_scroll) nv_scroll = nv_sel;
    if (nv_sel >= nv_scroll + vis) nv_scroll = nv_sel - vis + 1;
    static st_status_t st;
    st_get(&st);
    for (int i = nv_scroll; i < nv_n && i < nv_scroll + vis; i++, y += LINE) {
        const ol_item_t *it = &nv_items[i];
        const int sel = nv_sel == i, now = st.state != ST_IDLE && st.item.kind == it->kind && !strcmp(st.item.ref, it->ref);
        row_bg(i, y, sel);
        textf(56, y, BODY, now ? C_GREEN : sel ? C_ACCENT : C_TEXT, "%s%s", nv_find_fav(it) >= 0 ? "*" : " ",
              nv_show(it->title[0] ? it->title : it->ref, 50));
        char len[16] = "";
        if (it->live) snprintf(len, sizeof len, "en vivo");
        else if (it->len_s) nv_time(len, sizeof len, it->len_s);
        text(1310, y + 4, SMALL, C_DIM, nv_show(it->sub, 26));
        text(SCR_W - 170, y + 4, SMALL, it->live ? C_RED : C_DIM, len);
    }
}

static void nv_init(void) {
    nv_items = calloc(OL_MAX_RESULTS, sizeof *nv_items);
    nv_favs = calloc(NV_MAX_FAVS + 1, sizeof *nv_favs);
    nv_q = calloc(OL_MAX_RESULTS, sizeof *nv_q);
    if (!nv_items || !nv_favs || !nv_q) { lg("en linea: sin memoria"); idle_forever(); }
    /* escribir en una conexion que el otro lado cerro no tiene que cerrar la app */
    struct sigaction ign;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    sigaction(SIGPIPE, &ign, NULL);

    nv_favs_load();
    nv_publish();
    net_start();
    st_start();
    phone_logs(g_data_dir);
    if (phone_start() == 0) phone_address(nv_phone, sizeof nv_phone);
}
