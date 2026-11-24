#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "p8_cstore.h"
#include "p8_dialog.h"
#include "p8_editor.h"
#include "p8_editor_code.h"
#include "p8_editor_map.h"
#include "p8_editor_music.h"
#include "p8_editor_sfx.h"
#include "p8_editor_sprite.h"
#include "p8_editor_tab.h"
#include "p8_emu.h"
#include "p8_input.h"
#include "p8_options.h"
#include "p8_overlay_helper.h"
#include "p8_parser.h"
#include "scancodes.h"
#include "strtcpy.h"

extern void draw_file_name(const char *str, int x, int y, int col);

static void editor_screen_show();
static void editor_screen_hide();

#define AUTOSAVE_FILE_NAME          "_autosav.p8"
#define AUTOSAVE_METADATA_FILE_NAME "_autosav.txt"

#define EDITOR_BG_NORMAL      DIALOG_BG_NORMAL
#define EDITOR_TEXT_NORMAL    DIALOG_TEXT_NORMAL

static p8_tab_t active_tab = P8_TAB_CODE;
static bool cart_modified = false;

/* Screen memory saving/restoring */
static uint8_t saved_main_screen[MEMORY_SCREEN_SIZE];

static char autosave_file_path[PATH_MAX];
static char autosave_metadata_file_path[PATH_MAX];

/* --- Tab dispatch table ----------------------------------------------------- */

static p8_editor_tab_t * const tab_subeditors[P8_TAB_COUNT] = {
    &p8_subeditor_code,
    &p8_subeditor_sprite,
    &p8_subeditor_map,
    &p8_subeditor_sfx,
    &p8_subeditor_music,
};

/* --- Title bar with tab strip ---------------------------------------------- */

static void draw_top(const p8_dialog_t *dialog, void *user_data, int x, int y, int width, int height, bool selected)
{
    (void)dialog; (void)user_data; (void)height; (void)selected;
    /* Inverted title bar background */
    overlay_draw_rectfill(x, y, x + width - 1, y + GLYPH_HEIGHT - 1, DIALOG_BG_INVERTED);

    /* File name on the left */
    char title[15];
    int n;
    if (m_current_cart_file_name[0]) {
        const char *base = strrchr(m_current_cart_file_name, '/');
        n = strtcpy(title, base ? base + 1 : m_current_cart_file_name, sizeof(title));
    } else {
        strtcpy(title, "untitled.p8", sizeof(title));
        n = 11; /* strlen(title) */
    }
    if (cart_modified) {
        if (n > 0 && n < sizeof(title) - 1) {
            title[n] = '*';
            title[n + 1] = '\0';
        } else {
            title[sizeof(title) - 2] = '*';
            title[sizeof(title) - 1] = '\0';
        }
    }
    draw_file_name(title, x + 1, y, DIALOG_TEXT_INVERTED);

    /* Tab labels right-aligned.  Each label is 3 chars wide (12 px) with a
     * 2 px gap between tabs; rightmost tab has no trailing gap. */
    int tab_x = x + width - 1;
    for (int t = P8_TAB_COUNT - 1; t >= 0; t--) {
        const char *lbl = tab_subeditors[t]->label;
        int lw = (int)strlen(lbl) * GLYPH_WIDTH;
        tab_x -= lw;
        bool active = (t == (int)active_tab);
        if (active) {
            overlay_draw_rectfill(tab_x, y, tab_x + lw - 1, y + GLYPH_HEIGHT - 1,
                                  DIALOG_BG_HIGHLIGHT);
            overlay_draw_simple_text(lbl, tab_x, y, DIALOG_TEXT_HIGHLIGHT);
        } else {
            overlay_draw_rectfill(tab_x, y, tab_x + lw - 1, y + GLYPH_HEIGHT - 1,
                                  6);
            overlay_draw_simple_text(lbl, tab_x, y, DIALOG_TEXT_INVERTED);
        }
        if (t > 0)
            tab_x -= 2; /* 2 px gap between tabs */
    }
}

static void draw_subeditor(const p8_dialog_t *dialog, void *user_data,
                           int x, int y, int width, int height, bool selected)
{
    (void) selected;
    tab_subeditors[active_tab]->draw(dialog, user_data, x, y, width, height);
}

/* --- Action handling ------------------------------------------------------- */

static void handle_action(p8_dialog_t *dialog, int action)
{
    if (EDITOR_ACTION_IS_SWITCH_TAB(action)) {
        if (tab_subeditors[active_tab]->hide)
            tab_subeditors[active_tab]->hide();
        active_tab = EDITOR_ACTION_GET_TAB(action);
        if (tab_subeditors[active_tab]->show)
            tab_subeditors[active_tab]->show();
        return;
    }
    switch (action) {
        case EDITOR_ACTION_SAVE_AS: {
            p8_dialog_t save_dialog;
            char file_name[128];
            strtcpy(file_name, m_current_cart_file_name[0] ? m_current_cart_file_name : "untitled.p8",
                    sizeof(file_name));
            p8_dialog_control_t controls[] = {
                DIALOG_INPUTBOX("file name", file_name, 128),
                DIALOG_SPACING(),
                DIALOG_BUTTONBAR(),
            };
            p8_dialog_init(&save_dialog, "save as", controls,
                           sizeof(controls) / sizeof(controls[0]), 130);
            p8_dialog_action_t result = p8_dialog_run(&save_dialog);
            p8_dialog_cleanup(&save_dialog);
            if (result.type == DIALOG_RESULT_ACCEPTED) {
                char resolved[sizeof(m_current_cart_file_name)];
                if (p8_resolve_relative_path(resolved, file_name, sizeof(resolved), true) < 0) {
                    const char *error_lines[] = { "invalid file name" };
                    p8_show_error_dialog(error_lines, 1, P8_ERROR_ERROR);
                    break;
                }
                strtcpy(m_current_cart_file_name, resolved, sizeof(m_current_cart_file_name));
                handle_action(dialog, EDITOR_ACTION_SAVE);
            }
            break;
        }
        case EDITOR_ACTION_SAVE: {
            if (!m_current_cart_file_name[0]) {
                handle_action(dialog, EDITOR_ACTION_SAVE_AS);
                break;
            }
            for (int i = 0; i < P8_TAB_COUNT; i++) {
                if (tab_subeditors[i]->sync)
                    tab_subeditors[i]->sync();
            }
            int ret = write_cart_p8(m_current_cart_file_name, m_lua_script, m_cart_memory, m_cart_label);
            if (ret == 0) {
                cart_modified = false;
            } else {
                const char *error_lines[] = { "failed to save cart" };
                p8_show_error_dialog(error_lines, 1, P8_ERROR_ERROR);
            }
            break;
        }
        case EDITOR_ACTION_RUN: {
            editor_screen_hide();
            if (p8_run() != 0)
                p8_show_lua_error_dialog();
            editor_screen_show();
            break;
        }
        case EDITOR_ACTION_NEW: {
            if (cart_modified) {
                p8_dialog_t dlg;
                p8_dialog_control_t ctrls[] = {
                    DIALOG_LABEL("cart is modified"),
                    DIALOG_LABEL("discard changes?"),
                    DIALOG_SPACING(),
                    DIALOG_BUTTONBAR_YES_NO(),
                };
                p8_dialog_init(&dlg, "new cart", ctrls, 4, 0);
                p8_dialog_action_t res = p8_dialog_run(&dlg);
                p8_dialog_cleanup(&dlg);
                if (res.type != DIALOG_RESULT_ACCEPTED)
                    break;
            }
            p8_new_cart();
            break;
        }
        case EDITOR_ACTION_QUIT: {
            p8_quit();
            break;
        }
        case EDITOR_ACTION_GOTO_REPL:
            /* Handled by main loop via screen switching */
            break;
        default:
            break;
    }
}

/* --- Autosave -------------------------------------------------------------- */

void p8_editor_autoload(void)
{
    if (!autosave_file_path[0] || !autosave_metadata_file_path[0]) return;
    if (access(autosave_file_path, F_OK) == 0) {
        if (p8_load(autosave_file_path, NULL, NULL, NULL) == 0) {
            FILE *fh = fopen(autosave_metadata_file_path, "rt");
            if (fh) {
                if (fgets(m_current_cart_file_name, sizeof(m_current_cart_file_name), fh)) {
                    size_t len = strlen(m_current_cart_file_name);
                    if (len > 0 && m_current_cart_file_name[len - 1] == '\n')
                        m_current_cart_file_name[len - 1] = '\0';
                }
                if (fgets(m_current_cart_dir, sizeof(m_current_cart_dir), fh)) {
                    size_t len = strlen(m_current_cart_dir);
                    if (len > 0 && m_current_cart_dir[len - 1] == '\n')
                        m_current_cart_dir[len - 1] = '\0';
                }
                if (fgets(m_bbs_cart_id, sizeof(m_bbs_cart_id), fh)) {
                    size_t len = strlen(m_bbs_cart_id);
                    if (len > 0 && m_bbs_cart_id[len - 1] == '\n')
                        m_bbs_cart_id[len - 1] = '\0';
                }
                fclose(fh);
            }
            for (int i = 0; i < P8_TAB_COUNT; i++) {
                if (tab_subeditors[i]->invalidate)
                    tab_subeditors[i]->invalidate();
            }
            cart_modified = true;
            remove(autosave_file_path);
            remove(autosave_metadata_file_path);
        }
    }
}

void p8_editor_autosave(void)
{
    if (!g_options.autosave_enabled) return;
    if (!autosave_file_path[0] || !autosave_metadata_file_path[0]) return;
    if (cart_modified) {
        for (int i = 0; i < P8_TAB_COUNT; i++) {
            if (tab_subeditors[i]->sync)
                tab_subeditors[i]->sync();
        }
        int ret = write_cart_p8(autosave_file_path, m_lua_script, m_cart_memory, m_cart_label);
        if (ret == 0) {
            FILE *fh = fopen(autosave_metadata_file_path, "wt");
            if (fh) {
                fprintf(fh, "%s\n", m_current_cart_file_name);
                fprintf(fh, "%s\n", m_current_cart_dir);
                fprintf(fh, "%s\n", m_bbs_cart_id);
                fclose(fh);
            }
            cart_modified = false;
        }
    }
}

static p8_dialog_control_t editor_controls[] = {
    DIALOG_CUSTOM_CONTROL(P8_WIDTH, GLYPH_HEIGHT, draw_top, NULL),
    DIALOG_CUSTOM_CONTROL(P8_WIDTH, P8_HEIGHT - GLYPH_HEIGHT, draw_subeditor, NULL),
};
static p8_dialog_t editor_dialog;

static void editor_screen_init(void)
{
    for (int i = 0; i < P8_TAB_COUNT; i++) {
        if (tab_subeditors[i]->init)
            tab_subeditors[i]->init();
    }
    p8_make_full_path(autosave_file_path, sizeof(autosave_file_path), DEFAULT_CARTS_PATH, AUTOSAVE_FILE_NAME);
    p8_make_full_path(autosave_metadata_file_path, sizeof(autosave_metadata_file_path), DEFAULT_CARTS_PATH, AUTOSAVE_METADATA_FILE_NAME);
    p8_dialog_init(&editor_dialog, NULL, editor_controls, sizeof(editor_controls) / sizeof(editor_controls[0]), P8_WIDTH);
    editor_dialog.draw_border = false;
    editor_dialog.padding = 0;
}

static void editor_screen_shutdown(void)
{
    p8_dialog_cleanup(&editor_dialog);
    p8_editor_autosave();
    for (int i = 0; i < P8_TAB_COUNT; i++) {
        if (tab_subeditors[i]->shutdown)
            tab_subeditors[i]->shutdown();
    }
}

static void editor_screen_show(void)
{
    /* Save current screen memory before showing editor */
    memcpy(saved_main_screen, m_memory + MIN(m_memory[MEMORY_SCREEN_PHYS] << 8, 0xe000), MEMORY_SCREEN_SIZE);

    p8_dialog_set_showing(&editor_dialog, true);
    if (tab_subeditors[active_tab]->show)
        tab_subeditors[active_tab]->show();

    /* Clear main screen memory */
    memset(m_memory + MIN(m_memory[MEMORY_SCREEN_PHYS] << 8, 0xe000), 0, MEMORY_SCREEN_SIZE);
}

static void editor_screen_hide(void)
{
    if (tab_subeditors[active_tab]->hide)
        tab_subeditors[active_tab]->hide();
    p8_dialog_set_showing(&editor_dialog, false);
    for (int i=0; i < P8_TAB_COUNT; i++) {
        if (tab_subeditors[i]->sync)
            tab_subeditors[i]->sync();
    }

    /* Restore saved screen memory */
    memcpy(m_memory + MIN(m_memory[MEMORY_SCREEN_PHYS] << 8, 0xe000), saved_main_screen, MEMORY_SCREEN_SIZE);
}

static void editor_screen_draw(int x, int y, int w, int h)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;

    p8_dialog_draw(&editor_dialog);

    /* Draw cursor on top of everything */
    overlay_draw_mouse_cursor(m_mouse_x, m_mouse_y);
}

static void editor_screen_update(void)
{
    if (tab_subeditors[active_tab]->update)
        tab_subeditors[active_tab]->update();

    editor_dialog.cursor_blink++;
}

static void editor_screen_handle_keypress(int scancode, int keypress, int keymod)
{
    int editor_action = EDITOR_ACTION_NONE;

    /* Global editor shortcuts (all tabs) */
    switch (scancode) {
        case SCANCODE_F1: editor_action = EDITOR_ACTION_SWITCH_TAB(P8_TAB_CODE);   break;
        case SCANCODE_F2: editor_action = EDITOR_ACTION_SWITCH_TAB(P8_TAB_SPRITE); break;
        case SCANCODE_F3: editor_action = EDITOR_ACTION_SWITCH_TAB(P8_TAB_MAP);    break;
        case SCANCODE_F4: editor_action = EDITOR_ACTION_SWITCH_TAB(P8_TAB_SFX);    break;
        case SCANCODE_F5: editor_action = EDITOR_ACTION_SWITCH_TAB(P8_TAB_MUSIC);  break;
        case SCANCODE_F6: editor_action = EDITOR_ACTION_QUIT;                       break;
        case SCANCODE_F7: editor_action = EDITOR_ACTION_GOTO_REPL;                  break;
        case SCANCODE_LEFT: if (keymod & KMOD_ALT) editor_action = EDITOR_ACTION_SWITCH_TAB((active_tab == 0) ? P8_TAB_COUNT - 1 : active_tab - 1); break;
        case SCANCODE_RIGHT: if (keymod & KMOD_ALT) editor_action = EDITOR_ACTION_SWITCH_TAB((active_tab == P8_TAB_COUNT - 1) ? 0 : active_tab + 1); break;
        case SCANCODE_R: if (keymod & KMOD_CTRL) editor_action = EDITOR_ACTION_RUN; break;
        case SCANCODE_S: if (keymod & KMOD_CTRL) editor_action = EDITOR_ACTION_SAVE; break;
        case SCANCODE_N: if (keymod & KMOD_CTRL) editor_action = EDITOR_ACTION_NEW; break;
        //case SCANCODE_A: if (keymod & KMOD_CTRL) editor_action = EDITOR_ACTION_SAVE_AS; break;
        default: break;
    }
    if (editor_action != EDITOR_ACTION_NONE) {
        handle_action(&editor_dialog, editor_action);
        return;
    }

    tab_subeditors[active_tab]->handle_keypress(scancode, keypress, keymod);
}

static void editor_screen_handle_mouse_buttons(int mx, int my, int buttons, int buttonsp, int keymod)
{
    /* --- Tab-strip click (top bar, y < GLYPH_HEIGHT) --- */
    int editor_action = EDITOR_ACTION_NONE;
    if ((buttonsp & 1) && my < GLYPH_HEIGHT) {
        int tab_x = P8_WIDTH - 1;
        for (int t = P8_TAB_COUNT - 1; t >= 0; t--) {
            const char *lbl = tab_subeditors[t]->label;
            int lw = (int)strlen(lbl) * GLYPH_WIDTH;
            tab_x -= lw;
            if (mx >= tab_x && mx < tab_x + lw) {
                editor_action = EDITOR_ACTION_SWITCH_TAB((p8_tab_t)t);
                break;
            }
            if (t > 0)
                tab_x -= 2;  /* 2 px gap between tabs */
        }
    }
    if (editor_action != EDITOR_ACTION_NONE) {
        handle_action(&editor_dialog, editor_action);
        return;
    }

    /* --- Sub-editor mouse button input --- */
    if (tab_subeditors[active_tab]->handle_mouse_buttons)
        tab_subeditors[active_tab]->handle_mouse_buttons(mx, my, buttons, buttonsp, keymod);
}

static void editor_screen_handle_mouse_move(int mx, int my, int mx_rel, int my_rel, int buttons, int keymod)
{
    if (tab_subeditors[active_tab]->handle_mouse_move)
        tab_subeditors[active_tab]->handle_mouse_move(mx, my, mx_rel, my_rel, buttons, keymod);
}

static void editor_screen_handle_mouse_wheel(int mx, int my, int wheel, int buttons, int keymod)
{
    (void)mx; (void)my; (void)wheel; (void)buttons; (void)keymod;
    /* Tab strip doesn't handle wheel - sub-editors will */
    if (tab_subeditors[active_tab]->handle_mouse_wheel)
        tab_subeditors[active_tab]->handle_mouse_wheel(mx, my, wheel, buttons, keymod);
}

static bool editor_screen_handle_buttons(int button_mask, int buttonp_mask)
{
    bool buttons_handled = false;
    if (tab_subeditors[active_tab]->handle_buttons)
        buttons_handled = tab_subeditors[active_tab]->handle_buttons(button_mask, buttonp_mask);
    return buttons_handled;
}

void p8_editor_invalidate(void)
{
    for (int i = 0; i < P8_TAB_COUNT; i++) {
        if (tab_subeditors[i]->invalidate)
            tab_subeditors[i]->invalidate();
    }
    if (m_lua_script[0] == '\0')
        cart_modified = false;
}

void p8_editor_mark_modified(void)
{
    cart_modified = true;
}

void p8_editor_sync(void)
{
    for (int i = 0; i < P8_TAB_COUNT; i++) {
        if (tab_subeditors[i]->sync)
            tab_subeditors[i]->sync();
    }
}

void p8_editor_set_tab(p8_tab_t tab)
{
    if (tab < P8_TAB_COUNT) {
        if (tab_subeditors[active_tab]->hide)
            tab_subeditors[active_tab]->hide();
        active_tab = tab;
        if (tab_subeditors[active_tab]->show)
            tab_subeditors[active_tab]->show();
    }
}

p8_screen_t p8_screen_edit = {
    .init = editor_screen_init,
    .shutdown = editor_screen_shutdown,
    .show = editor_screen_show,
    .hide = editor_screen_hide,
    .draw = editor_screen_draw,
    .update = editor_screen_update,
    .handle_keypress = editor_screen_handle_keypress,
    .handle_mouse_move = editor_screen_handle_mouse_move,
    .handle_mouse_buttons = editor_screen_handle_mouse_buttons,
    .handle_mouse_wheel = editor_screen_handle_mouse_wheel,
    .handle_buttons = editor_screen_handle_buttons
};
