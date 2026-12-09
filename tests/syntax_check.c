/* Checks the syntax engine on its own: no terminal, no editor.
 *
 * Each case names a file, so the language is detected the way the editor
 * detects it, and asks for one span on one line.  Built and run by
 * tests/syntax.sh. */

#include <stdio.h>
#include <string.h>
#include "syntax.h"

static int fails = 0;

static void span_at(const char *file, char **lines, int count, int line_idx,
                    int start, int end, TokenType type, const char *name) {
    syntax_set_file(file);
    syntax_scan(lines, count);

    Span spans[MAX_SPANS];
    int n = syntax_spans(line_idx, lines[line_idx], spans);
    for (int i = 0; i < n; i++) {
        if (spans[i].start == start && spans[i].end == end && spans[i].type == type) {
            printf("ok   %s\n", name);
            return;
        }
    }

    printf("FAIL %s\n", name);
    printf("       wanted span %d..%d type %d\n", start, end, (int)type);
    for (int i = 0; i < n; i++)
        printf("       got    span %d..%d type %d\n",
               spans[i].start, spans[i].end, (int)spans[i].type);
    fails++;
}

int main(void) {
    char *json[] = { "{\"name\": \"qi\", \"ok\": true}" };
    span_at("data.json", json, 1, 0, 1, 7, TOK_STRING,
            "JSON: a key is a string");
    span_at("data.json", json, 1, 0, 21, 25, TOK_KEYWORD,
            "JSON: true is a keyword");

    char *jsonc[] = { "{ \"a\": 1 }" };
    span_at("data.jsonc", jsonc, 1, 0, 7, 8, TOK_PREPROC,
            "JSON: a number");
    char *jsonc_comment[] = { "// note" };
    span_at("data.jsonc", jsonc_comment, 1, 0, 0, 7, TOK_COMMENT,
            "JSON: a // comment, which is what a .jsonc file uses");

    char *yaml_key[] = { "name: qi" };
    span_at("conf.yml", yaml_key, 1, 0, 0, 4, TOK_PREPROC,
            "YAML: a key");
    char *yaml_item[] = { "- name: qi" };
    span_at("conf.yaml", yaml_item, 1, 0, 2, 6, TOK_PREPROC,
            "YAML: the key after a list dash");
    char *yaml_comment[] = { "# note" };
    span_at("conf.yml", yaml_comment, 1, 0, 0, 6, TOK_COMMENT,
            "YAML: a comment");
    char *yaml_string[] = { "ok: \"yes\"" };
    span_at("conf.yml", yaml_string, 1, 0, 4, 9, TOK_STRING,
            "YAML: a quoted value is a string, not a keyword");

    char *html[] = { "<div class=\"x\">" };
    span_at("page.html", html, 1, 0, 1, 4, TOK_KEYWORD,
            "HTML: the tag name");
    span_at("page.html", html, 1, 0, 11, 14, TOK_STRING,
            "HTML: an attribute value");

    char *xml[] = { "<!-- a", "b -->" };
    span_at("doc.xml", xml, 2, 0, 0, 6, TOK_COMMENT,
            "XML: the line a comment opens on");
    span_at("doc.xml", xml, 2, 1, 0, 5, TOK_COMMENT,
            "XML: a comment that runs over lines");

    char *go[] = { "func main() {}" };
    span_at("main.go", go, 1, 0, 0, 4, TOK_KEYWORD,
            "Go: func is a keyword");
    char *go_raw[] = { "s := `raw`" };
    span_at("main.go", go_raw, 1, 0, 5, 10, TOK_STRING,
            "Go: a raw string");

    char *sql[] = { "select * from t" };
    span_at("q.sql", sql, 1, 0, 0, 6, TOK_KEYWORD,
            "SQL: a lower-case keyword");
    char *sql_upper[] = { "SELECT 1;" };
    span_at("q.sql", sql_upper, 1, 0, 0, 6, TOK_KEYWORD,
            "SQL: an upper-case keyword");
    char *sql_comment[] = { "-- note" };
    span_at("q.sql", sql_comment, 1, 0, 0, 7, TOK_COMMENT,
            "SQL: a line comment");

    char *plain[] = { "select * from t" };
    syntax_set_file("notes.txt");
    syntax_scan(plain, 1);
    Span spans[MAX_SPANS];
    if (syntax_spans(0, plain[0], spans) == 0) {
        printf("ok   %s\n", "a file with no language has no spans");
    } else {
        printf("FAIL a file with no language has no spans\n");
        fails++;
    }

    if (fails) {
        printf("syntax: %d failure(s)\n", fails);
        return 1;
    }
    return 0;
}
