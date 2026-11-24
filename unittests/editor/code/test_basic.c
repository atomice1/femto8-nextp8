/**
 * test_basic.c - Basic editor state management tests
 */

#include "p8_editor_code_test_common.h"

/* Test: State initialization */
void test_init(void **state)
{
    assert_null(lines);
    assert_null(line_lengths);
    assert_int_equal(line_count, 0);
    assert_int_equal(cursor_line, 0);
    assert_int_equal(cursor_col, 0);
    assert_int_equal(undo_depth, 0);
    assert_int_equal(redo_depth, 0);
}

/* Test: State shutdown and re-init is clean */
void test_shutdown(void **state)
{
    split_lines("Hello\nWorld\n");
    move_cursor_to(1, 2);
    code_handle_keypress(0, 't', 0);
    code_handle_keypress(0, 'e', 0);
    code_handle_keypress(0, 's', 0);
    code_handle_keypress(0, 't', 0);

    code_shutdown();
    code_init();

    assert_null(lines);
    assert_null(line_lengths);
    assert_int_equal(line_count, 0);
    assert_int_equal(cursor_line, 0);
    assert_int_equal(cursor_col, 0);
    assert_int_equal(undo_depth, 0);
    assert_int_equal(redo_depth, 0);
}

/* Test: invalidating while the code tab is hidden must not wipe the script
 * on the next sync (e.g. a cart loaded while another editor tab is active). */
void test_invalidate_hidden_then_sync(void **state)
{
    char script[64] = "print(1)\nprint(2)\n";
    char *saved_script = m_lua_script;
    m_lua_script = script;

    code_show();
    code_hide();
    code_invalidate();
    code_sync();

    assert_string_equal(script, "print(1)\nprint(2)\n");

    code_shutdown();
    code_init();
    m_lua_script = saved_script;
}
