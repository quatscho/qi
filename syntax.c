#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "syntax.h"

/* ---------- language IDs ---------- */
typedef enum {
    LANG_NONE,
    LANG_C,
    LANG_PYTHON,
    LANG_SHELL,
    LANG_MAKEFILE,
    LANG_MARKDOWN,
    LANG_LUA,
    LANG_JAVASCRIPT,
    LANG_RUST,
    LANG_PHP,
    LANG_CSS,
    LANG_JSON,
    LANG_YAML,
    LANG_HTML,
    LANG_GO,
    LANG_SQL,
} Language;

static Language current_lang = LANG_NONE;

/* ---------- per-line block-comment state ----------
 * in_block[i] == 1 means line i starts inside a block comment (C only). */
static char *in_block = NULL;
static int   in_block_cap = 0;

/* ---------- keyword tables ---------- */
static const char *kw_c[] = {
    "auto","break","case","char","const","continue","default","do","double",
    "else","enum","extern","float","for","goto","if","inline","int","long",
    "register","restrict","return","short","signed","sizeof","static","struct",
    "switch","typedef","union","unsigned","void","volatile","while",
    /* common C99/C11 additions */
    "_Bool","_Complex","_Generic","_Imaginary","_Noreturn","_Static_assert",
    "_Thread_local","NULL","true","false",
    NULL
};

static const char *kw_python[] = {
    "False","None","True","and","as","assert","async","await","break","class",
    "continue","def","del","elif","else","except","finally","for","from",
    "global","if","import","in","is","lambda","nonlocal","not","or","pass",
    "raise","return","try","while","with","yield",
    NULL
};

static const char *kw_shell[] = {
    "if","then","else","elif","fi","for","while","do","done","case","esac",
    "in","function","return","export","local","readonly","shift","unset",
    "true","false","exit","echo","source",
    NULL
};

static const char *kw_lua[] = {
    "and","break","do","else","elseif","end","false","for","function","goto",
    "if","in","local","nil","not","or","repeat","return","then","true",
    "until","while",
    NULL
};

static const char *kw_js[] = {
    "break","case","catch","class","const","continue","debugger","default",
    "delete","do","else","export","extends","false","finally","for","function",
    "if","import","in","instanceof","let","new","null","return","static",
    "super","switch","this","throw","true","try","typeof","undefined","var",
    "void","while","with","yield","async","await","of",
    NULL
};

static const char *kw_php[] = {
    "abstract","and","array","as","break","callable","case","catch","class",
    "clone","const","continue","declare","default","die","do","echo","else",
    "elseif","empty","enddeclare","endfor","endforeach","endif","endswitch",
    "endwhile","eval","exit","extends","final","finally","fn","for",
    "foreach","function","global","goto","if","implements","include",
    "include_once","instanceof","insteadof","interface","isset","list",
    "match","namespace","new","null","or","print","private","protected",
    "public","readonly","require","require_once","return","static","switch",
    "throw","trait","try","unset","use","var","while","xor","yield",
    "true","false","NULL","TRUE","FALSE",
    NULL
};

static const char *kw_rust[] = {
    "as","async","await","break","const","continue","crate","dyn","else",
    "enum","extern","false","fn","for","if","impl","in","let","loop","match",
    "mod","move","mut","pub","ref","return","self","Self","static","struct",
    "super","trait","true","type","union","unsafe","use","where","while",
    NULL
};

static const char *kw_css[] = {
    "margin","padding","background","color","font","font-size","font-family",
    "font-weight","display","flex","grid","position","top","right","bottom",
    "left","width","height","max-width","max-height","min-width","min-height",
    "border","border-radius","box-shadow","opacity","overflow","cursor",
    "z-index","align-items","justify-content","flex-direction","transform",
    "transition","animation","important","inherit","initial","unset","none",
    "block","inline","inline-block","relative","absolute","fixed","sticky",
    "auto","center","hidden","visible",
    NULL
};

static const char *kw_json[] = {
    "true","false","null",
    NULL
};

static const char *kw_yaml[] = {
    "true","false","null","yes","no","on","off","~",
    NULL
};

static const char *kw_go[] = {
    "break","case","chan","const","continue","default","defer","else",
    "fallthrough","for","func","go","goto","if","import","interface",
    "map","package","range","return","select","struct","switch","type",
    "var","true","false","nil","iota",
    NULL
};

/* SQL keywords are matched without regard to case, so the list is upper case. */
static const char *kw_sql[] = {
    "SELECT","FROM","WHERE","INSERT","INTO","VALUES","UPDATE","SET",
    "DELETE","CREATE","TABLE","INDEX","VIEW","DROP","ALTER","ADD",
    "JOIN","LEFT","RIGHT","INNER","OUTER","ON","GROUP","BY","ORDER",
    "HAVING","LIMIT","OFFSET","DISTINCT","AS","AND","OR","NOT","NULL",
    "IS","IN","LIKE","BETWEEN","UNION","ALL","CASE","WHEN","THEN",
    "ELSE","END","PRIMARY","KEY","FOREIGN","REFERENCES","DEFAULT",
    "CONSTRAINT","UNIQUE","CHECK","EXISTS","BEGIN","COMMIT","ROLLBACK",
    "TRANSACTION","WITH","ASC","DESC","IF","REPLACE","TRUNCATE",
    "DECLARE","PROCEDURE","FUNCTION","TRIGGER","RETURNS","BOOLEAN",
    "INTEGER","TEXT","VARCHAR","CHAR","DATE","TIMESTAMP","SERIAL",
    "BIGINT","SMALLINT","DECIMAL","FLOAT","DOUBLE","REAL",
    NULL
};

/* ---------- language detection ---------- */
typedef struct {
    const char *name;   /* whole basename, or extension without the dot */
    Language    lang;
} LangRule;

/* Whole basenames win over extensions. */
static const LangRule base_rules[] = {
    { "Makefile",      LANG_MAKEFILE },
    { "makefile",      LANG_MAKEFILE },
    { ".zshrc",        LANG_SHELL },
    { "zshrc",         LANG_SHELL },
    { ".zshenv",       LANG_SHELL },
    { "zshenv",        LANG_SHELL },
    { ".zprofile",     LANG_SHELL },
    { "zprofile",      LANG_SHELL },
    { ".bashrc",       LANG_SHELL },
    { "bashrc",        LANG_SHELL },
    { ".bash_profile", LANG_SHELL },
    { "bash_profile",  LANG_SHELL },
    { ".profile",      LANG_SHELL },
    { "profile",       LANG_SHELL },
};

static const LangRule ext_rules[] = {
    { "c", LANG_C }, { "h", LANG_C }, { "cc", LANG_C },
    { "cpp", LANG_C }, { "cxx", LANG_C }, { "hpp", LANG_C },
    { "py", LANG_PYTHON }, { "pyw", LANG_PYTHON },
    { "sh", LANG_SHELL }, { "bash", LANG_SHELL }, { "zsh", LANG_SHELL },
    { "ksh", LANG_SHELL }, { "zshrc", LANG_SHELL }, { "bashrc", LANG_SHELL },
    { "md", LANG_MARKDOWN }, { "markdown", LANG_MARKDOWN },
    { "lua", LANG_LUA },
    { "js", LANG_JAVASCRIPT }, { "mjs", LANG_JAVASCRIPT }, { "ts", LANG_JAVASCRIPT },
    { "tsx", LANG_JAVASCRIPT }, { "jsx", LANG_JAVASCRIPT },
    { "rs", LANG_RUST },
    { "php", LANG_PHP }, { "php3", LANG_PHP }, { "php4", LANG_PHP },
    { "php5", LANG_PHP }, { "phtml", LANG_PHP },
    { "css", LANG_CSS },
    { "json", LANG_JSON }, { "jsonc", LANG_JSON }, { "jsonl", LANG_JSON },
    { "yaml", LANG_YAML }, { "yml", LANG_YAML },
    { "html", LANG_HTML }, { "htm", LANG_HTML }, { "xhtml", LANG_HTML },
    { "xml", LANG_HTML }, { "svg", LANG_HTML }, { "xsl", LANG_HTML },
    { "xslt", LANG_HTML },
    { "go", LANG_GO },
    { "sql", LANG_SQL },
};

/* Set current_lang from the first rule whose name matches key exactly.
 * Returns 1 when a rule matched. */
static int set_lang_from_rules(const LangRule *rules, size_t count, const char *key) {
    for (size_t i = 0; i < count; i++) {
        if (strcmp(key, rules[i].name) == 0) {
            current_lang = rules[i].lang;
            return 1;
        }
    }
    return 0;
}

void syntax_set_file(const char *filename) {
    current_lang = LANG_NONE;
    if (!filename) return;

    const char *base = strrchr(filename, '/');
    base = base ? base + 1 : filename;

    /* Makefile.<suffix> (Makefile.am, Makefile.in) is a prefix rule. */
    if (strncmp(base, "Makefile.", sizeof("Makefile.") - 1) == 0) {
        current_lang = LANG_MAKEFILE;
        return;
    }

    if (set_lang_from_rules(base_rules, sizeof(base_rules) / sizeof(base_rules[0]), base))
        return;

    const char *ext = strrchr(base, '.');
    if (!ext) return;
    set_lang_from_rules(ext_rules, sizeof(ext_rules) / sizeof(ext_rules[0]), ext + 1);
}

/* ---------- block-comment pre-scan (C, Markdown code blocks, PHP, CSS) ---------- */
void syntax_scan(char **lines, int count) {
    /* Grow state array if needed */
    if (count > in_block_cap) {
        free(in_block);
        in_block = calloc(count + 64, sizeof(char));
        in_block_cap = count + 64;
    } else if (in_block) {
        memset(in_block, 0, in_block_cap);
    }

    if (!in_block) return;

    if (current_lang == LANG_MARKDOWN) {
        int inside = 0;
        for (int i = 0; i < count; i++) {
            in_block[i] = (char)inside;
            const char *p = lines[i];
            /* Skip leading whitespace */
            while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "```", 3) == 0) {
                inside = !inside;
            }
        }
        return;
    }

    /* HTML and XML comments run over lines the same way. */
    if (current_lang == LANG_HTML) {
        int inside = 0;
        for (int i = 0; i < count; i++) {
            in_block[i] = (char)inside;
            const char *p = lines[i];
            while (*p) {
                size_t left = strlen(p);
                if (!inside && left >= 4 && strncmp(p, "<!--", 4) == 0) {
                    inside = 1; p += 4; continue;
                }
                if (inside && left >= 3 && strncmp(p, "-->", 3) == 0) {
                    inside = 0; p += 3; continue;
                }
                p++;
            }
        }
        return;
    }

    if (current_lang != LANG_C && current_lang != LANG_PHP && current_lang != LANG_CSS
        && current_lang != LANG_GO && current_lang != LANG_SQL) return;

    int sql = (current_lang == LANG_SQL);
    int inside = 0;
    for (int i = 0; i < count; i++) {
        in_block[i] = (char)inside;
        const char *p = lines[i];
        int in_str = 0, in_chr = 0;
        while (*p) {
            if (!inside && !in_str && !in_chr && p[0]=='/' && p[1] && p[1]=='*') {
                inside = 1; p += 2; continue;
            }
            if (inside && p[0]=='*' && p[1] && p[1]=='/') {
                inside = 0; p += 2; continue;
            }
            if (!inside) {
                if (!in_chr && p[0]=='"') in_str = !in_str;
                if (!in_str && p[0]=='\'') in_chr = !in_chr;
                /* line comment ends the scan for this line */
                if (!in_str && !in_chr && p[0]=='/' && p[1] && p[1]=='/') break;
                if (!in_str && !in_chr && sql && p[0]=='-' && p[1] && p[1]=='-') break;
            }
            p++;
        }
    }
}

/* SQL keywords are matched without regard to case. */
static int match_keyword_ci(const char *line, int j, int len,
                            const char **kws, int *kw_len_out) {
    for (int k = 0; kws[k]; k++) {
        int kl = (int)strlen(kws[k]);
        if (j + kl > len) continue;
        if (strncasecmp(line + j, kws[k], kl) != 0) continue;
        if (j > 0 && (isalnum((unsigned char)line[j-1]) || line[j-1]=='_'))
            continue;
        char next = line[j + kl];
        if (isalnum((unsigned char)next) || next == '_') continue;
        *kw_len_out = kl;
        return 1;
    }
    return 0;
}

/* ---------- helper: try to match a keyword at position j ---------- */
static int match_keyword(const char *line, int j, int len,
                         const char **kws, int *kw_len_out) {
    for (int k = 0; kws[k]; k++) {
        int kl = (int)strlen(kws[k]);
        if (j + kl > len) continue;
        if (strncmp(line + j, kws[k], kl) != 0) continue;
        /* must not be preceded by an identifier character */
        if (j > 0 && (isalnum((unsigned char)line[j-1]) || line[j-1]=='_'))
            continue;
        /* must not be followed by an identifier character */
        char next = line[j + kl];
        if (isalnum((unsigned char)next) || next == '_') continue;
        *kw_len_out = kl;
        return 1;
    }
    return 0;
}

/* ---------- add a span (merge with previous if same type and adjacent) ---------- */
static int add_span(Span *spans, int n, int start, int end, TokenType type) {
    if (n > 0 && spans[n-1].type == type && spans[n-1].end == start) {
        spans[n-1].end = end;
        return n;
    }
    if (n >= MAX_SPANS) return n;
    spans[n].start = start;
    spans[n].end   = end;
    spans[n].type  = type;
    return n + 1;
}

/* ---------- main span generator ---------- */
int syntax_spans(int line_idx, const char *line, Span *spans) {
    if (current_lang == LANG_NONE) return 0;

    int len = (int)strlen(line);
    int n   = 0;

    /* --- Markdown Syntax Highlighting --- */
    if (current_lang == LANG_MARKDOWN) {
        int inside_block_md = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;
        int j = 0;

        /* Skip leading whitespace */
        while (j < len && (line[j] == ' ' || line[j] == '\t')) j++;

        /* Code Block Fence (```) or inside multiline code fence */
        if (strncmp(line + j, "```", 3) == 0 || inside_block_md) {
            return add_span(spans, n, 0, len, TOK_COMMENT);
        }

        /* Headings (# Header) */
        if (line[j] == '#') {
            int h = j;
            while (h < len && line[h] == '#') h++;
            if (h < len && line[h] == ' ') {
                return add_span(spans, n, 0, len, TOK_PREPROC);
            }
        }

        /* Blockquotes (>) or Unordered List items (- , * , + ) */
        if (line[j] == '>' ||
           ((line[j] == '-' || line[j] == '*' || line[j] == '+') && j + 1 < len && line[j + 1] == ' ')) {
            n = add_span(spans, n, j, j + 1, TOK_PREPROC);
            j++;
        }

        /* Inline formatting scan */
        for (; j < len; j++) {
            /* Inline Code (`code`) */
            if (line[j] == '`') {
                int s = j; j++;
                while (j < len && line[j] != '`') j++;
                if (j < len && line[j] == '`') j++;
                n = add_span(spans, n, s, j, TOK_COMMENT);
                j--; continue;
            }

            /* Bold / Italic (**bold**, __bold__, *italic*, _italic_) */
            if ((line[j] == '*' || line[j] == '_')) {
                char delim = line[j];
                int count = (j + 1 < len && line[j + 1] == delim) ? 2 : 1;
                int s = j;
                j += count;
                while (j < len) {
                    if (line[j] == delim) {
                        if (count == 2 && j + 1 < len && line[j + 1] == delim) {
                            j += 2; break;
                        } else if (count == 1) {
                            j++; break;
                        }
                    }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_KEYWORD);
                j--; continue;
            }

            /* Links and Images ([text](url) or ![alt](url)) */
            if (line[j] == '[' || (line[j] == '!' && j + 1 < len && line[j + 1] == '[')) {
                int s = j;
                if (line[j] == '!') j++;
                if (line[j] == '[') {
                    while (j < len && line[j] != ']') j++;
                    if (j < len && line[j] == ']') {
                        j++;
                        if (j < len && line[j] == '(') {
                            while (j < len && line[j] != ')') j++;
                            if (j < len && line[j] == ')') j++;
                            n = add_span(spans, n, s, j, TOK_STRING);
                            j--; continue;
                        }
                    }
                }
            }
        }
        return n;
    }

    /* --- Makefile --- */
    if (current_lang == LANG_MAKEFILE) {
        /* comment */
        for (int j = 0; j < len; j++) {
            if (line[j] == '#') {
                if (j > 0) n = add_span(spans, n, 0, j, TOK_NORMAL);
                return add_span(spans, n, j, len, TOK_COMMENT);
            }
        }
        /* target rule: first non-whitespace word ending in ':' */
        int j = 0;
        while (j < len && (line[j]==' '||line[j]=='\t')) j++;
        int start = j;
        while (j < len && line[j] != ':' && line[j] != ' ') j++;
        if (j < len && line[j] == ':' && j > start)
            n = add_span(spans, n, start, j+1, TOK_KEYWORD);
        return n;
    }

    /* --- CSS --- */
    if (current_lang == LANG_CSS) {
        int j = 0;
        int inside_block_css = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;
        if (inside_block_css) {
            const char *close = strstr(line, "*/");
            if (!close) return add_span(spans, n, 0, len, TOK_COMMENT);
            int ce = (int)(close - line) + 2;
            n = add_span(spans, n, 0, ce, TOK_COMMENT);
            j = ce;
        }

        for (; j < len; j++) {
            /* Block comment */
            if (line[j] == '/' && j + 1 < len && line[j + 1] == '*') {
                int s = j; j += 2;
                while (j < len) {
                    if (line[j] == '*' && j + 1 < len && line[j + 1] == '/') { j += 2; break; }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_COMMENT);
                j--; continue;
            }
            /* Strings */
            if (line[j] == '"' || line[j] == '\'') {
                char str_ch = line[j]; int s = j; j++;
                while (j < len) {
                    if (line[j] == '\\') { j += 2; continue; }
                    if (line[j] == str_ch) { j++; break; }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_STRING);
                j--; continue;
            }
            /* At-rules (@media, @import, @keyframes, etc.) */
            if (line[j] == '@') {
                int s = j; j++;
                while (j < len && (isalnum((unsigned char)line[j]) || line[j] == '-')) j++;
                n = add_span(spans, n, s, j, TOK_PREPROC);
                j--; continue;
            }
            /* Hex colors (#fff, #ffffff) or ID Selectors */
            if (line[j] == '#') {
                int s = j; j++;
                while (j < len && (isxdigit((unsigned char)line[j]) || isalnum((unsigned char)line[j]) || line[j] == '-' || line[j] == '_')) j++;
                n = add_span(spans, n, s, j, TOK_PREPROC);
                j--; continue;
            }
            /* Class selectors (.class-name) */
            if (line[j] == '.' && j + 1 < len && (isalpha((unsigned char)line[j + 1]) || line[j + 1] == '-' || line[j + 1] == '_')) {
                int s = j; j++;
                while (j < len && (isalnum((unsigned char)line[j]) || line[j] == '-' || line[j] == '_')) j++;
                n = add_span(spans, n, s, j, TOK_KEYWORD);
                j--; continue;
            }
            /* Keywords and properties */
            int kl = 0;
            if (match_keyword(line, j, len, kw_css, &kl)) {
                n = add_span(spans, n, j, j + kl, TOK_KEYWORD);
                j += kl - 1; continue;
            }
        }
        return n;
    }

    /* --- Languages with single-char # line comments (Python, Shell) --- */
    if (current_lang == LANG_PYTHON || current_lang == LANG_SHELL) {
        const char **kws = (current_lang == LANG_PYTHON) ? kw_python : kw_shell;
        int in_str  = 0;
        char str_ch = 0;
        int j = 0;
        /* skip leading whitespace  emit as normal */
        while (j < len && (line[j]==' '||line[j]=='\t')) j++;

        for (; j < len; j++) {
            /* line comment */
            if (!in_str && line[j] == '#') {
                n = add_span(spans, n, j, len, TOK_COMMENT);
                return n;
            }
            /* string toggle */
            if (!in_str && (line[j]=='"' || line[j]=='\'')) {
                in_str = 1; str_ch = line[j];
                int start2 = j;
                j++;
                while (j < len) {
                    if (line[j]=='\\' && j+1<len) { j+=2; continue; }
                    if (line[j]==str_ch) { j++; break; }
                    j++;
                }
                n = add_span(spans, n, start2, j, TOK_STRING);
                in_str = 0; j--; continue;
            }
            /* keyword */
            int kl = 0;
            if (match_keyword(line, j, len, kws, &kl)) {
                n = add_span(spans, n, j, j+kl, TOK_KEYWORD);
                j += kl - 1;
            }
        }
        return n;
    }

    /* --- Lua --- */
    if (current_lang == LANG_LUA) {
        int j = 0;
        int in_str = 0; char str_ch = 0;
        for (; j < len; j++) {
            /* -- line comment */
            if (!in_str && line[j]=='-' && j+1<len && line[j+1]=='-') {
                n = add_span(spans, n, j, len, TOK_COMMENT);
                return n;
            }
            if (!in_str && (line[j]=='"'||line[j]=='\'')) {
                in_str=1; str_ch=line[j];
                int s=j; j++;
                while(j<len){if(line[j]=='\\'){j+=2;continue;}if(line[j]==str_ch){j++;break;}j++;}
                n=add_span(spans,n,s,j,TOK_STRING); in_str=0; j--; continue;
            }
            int kl=0;
            if(match_keyword(line,j,len,kw_lua,&kl)){
                n=add_span(spans,n,j,j+kl,TOK_KEYWORD); j+=kl-1;
            }
        }
        return n;
    }

    /* --- JavaScript / TypeScript --- */
    if (current_lang == LANG_JAVASCRIPT) {
        int j=0; int in_str=0; char str_ch=0;
        for(;j<len;j++){
            if(!in_str && line[j]=='/' && j+1<len && line[j+1]=='/'){
                n=add_span(spans,n,j,len,TOK_COMMENT); return n;
            }
            if(!in_str && (line[j]=='"'||line[j]=='\''||line[j]=='`')){
                in_str=1; str_ch=line[j]; int s=j; j++;
                while(j<len){if(line[j]=='\\'){j+=2;continue;}if(line[j]==str_ch){j++;break;}j++;}
                n=add_span(spans,n,s,j,TOK_STRING); in_str=0; j--; continue;
            }
            int kl=0;
            if(match_keyword(line,j,len,kw_js,&kl)){
                n=add_span(spans,n,j,j+kl,TOK_KEYWORD); j+=kl-1;
            }
        }
        return n;
    }

    /* --- PHP --- */
    if (current_lang == LANG_PHP) {
        int j=0; int in_str=0; char str_ch=0;
        /* block-comment state */
        int inside_block_php = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;
        if (inside_block_php) {
            const char *close = strstr(line, "*/");
            if (!close) return add_span(spans, n, 0, len, TOK_COMMENT);
            int ce = (int)(close - line) + 2;
            n = add_span(spans, n, 0, ce, TOK_COMMENT);
            j = ce;
        }
        for(;j<len;j++){
            /* block comment */
            if(!in_str && line[j]=='/' && j+1<len && line[j+1]=='*'){
                int s=j; j+=2;
                while(j<len){if(line[j]=='*'&&j+1<len&&line[j+1]=='/'){j+=2;break;}j++;}
                n=add_span(spans,n,s,j,TOK_COMMENT); j--; continue;
            }
            /* line comment // */
            if(!in_str && line[j]=='/' && j+1<len && line[j+1]=='/'){
                n=add_span(spans,n,j,len,TOK_COMMENT); return n;
            }
            /* line comment # */
            if(!in_str && line[j]=='#'){
                n=add_span(spans,n,j,len,TOK_COMMENT); return n;
            }
            /* PHP open/close tags as preprocessor */
            if(!in_str && line[j]=='<' && j+4<len && strncmp(line+j,"<?php",5)==0){
                n=add_span(spans,n,j,j+5,TOK_PREPROC); j+=4; continue;
            }
            if(!in_str && line[j]=='<' && j+1<len && line[j+1]=='?'){
                n=add_span(spans,n,j,j+2,TOK_PREPROC); j+=1; continue;
            }
            if(!in_str && line[j]=='?' && j+1<len && line[j+1]=='>'){
                n=add_span(spans,n,j,j+2,TOK_PREPROC); j+=1; continue;
            }
            /* strings */
            if(!in_str && (line[j]=='"'||line[j]=='\'' )){
                in_str=1; str_ch=line[j]; int s=j; j++;
                while(j<len){if(line[j]=='\\'){j+=2;continue;}if(line[j]==str_ch){j++;break;}j++;}
                n=add_span(spans,n,s,j,TOK_STRING); in_str=0; j--; continue;
            }
            /* variables: $identifier */
            if(!in_str && line[j]=='$' && j+1<len && (isalpha((unsigned char)line[j+1])||line[j+1]=='_')){
                int s=j; j++;
                while(j<len&&(isalnum((unsigned char)line[j])||line[j]=='_')) j++;
                n=add_span(spans,n,s,j,TOK_PREPROC); j--; continue;
            }
            int kl=0;
            if(match_keyword(line,j,len,kw_php,&kl)){
                n=add_span(spans,n,j,j+kl,TOK_KEYWORD); j+=kl-1; continue;
            }
        }
        return n;
    }

    /* --- Rust --- */
    if (current_lang == LANG_RUST) {
        int j=0; int in_str=0;
        for(;j<len;j++){
            if(!in_str && line[j]=='/' && j+1<len && line[j+1]=='/'){
                n=add_span(spans,n,j,len,TOK_COMMENT); return n;
            }
            if(!in_str && line[j]=='"'){
                in_str=1; int s=j; j++;
                while(j<len){if(line[j]=='\\'){j+=2;continue;}if(line[j]=='"'){j++;break;}j++;}
                n=add_span(spans,n,s,j,TOK_STRING); in_str=0; j--; continue;
            }
            int kl=0;
            if(match_keyword(line,j,len,kw_rust,&kl)){
                n=add_span(spans,n,j,j+kl,TOK_KEYWORD); j+=kl-1;
            }
        }
        return n;
    }

    /* --- JSON --- */
    if (current_lang == LANG_JSON) {
        for (int j = 0; j < len; j++) {
            /* .jsonc keeps // comments */
            if (line[j] == '/' && j + 1 < len && line[j + 1] == '/') {
                return add_span(spans, n, j, len, TOK_COMMENT);
            }
            if (line[j] == '"') {
                int s = j; j++;
                while (j < len) {
                    if (line[j] == '\\' && j + 1 < len) { j += 2; continue; }
                    if (line[j] == '"') { j++; break; }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_STRING);
                j--; continue;
            }
            /* A number, or a minus in front of one. */
            if (isdigit((unsigned char)line[j]) ||
                (line[j] == '-' && j + 1 < len && isdigit((unsigned char)line[j + 1]))) {
                int s = j; j++;
                while (j < len && (isdigit((unsigned char)line[j]) || line[j] == '.'
                                   || line[j] == 'e' || line[j] == 'E'
                                   || line[j] == '+' || line[j] == '-')) j++;
                n = add_span(spans, n, s, j, TOK_PREPROC);
                j--; continue;
            }
            int kl = 0;
            if (match_keyword(line, j, len, kw_json, &kl)) {
                n = add_span(spans, n, j, j + kl, TOK_KEYWORD);
                j += kl - 1;
            }
        }
        return n;
    }

    /* --- YAML --- */
    if (current_lang == LANG_YAML) {
        int j = 0;
        while (j < len && (line[j] == ' ' || line[j] == '\t')) j++;

        /* Document markers: --- and ... */
        if (len - j >= 3 &&
            (strncmp(line + j, "---", 3) == 0 || strncmp(line + j, "...", 3) == 0))
            n = add_span(spans, n, j, j + 3, TOK_PREPROC);

        /* A "- " list item; the key may follow it. */
        if (j < len && line[j] == '-' && (j + 1 == len || line[j + 1] == ' ')) {
            n = add_span(spans, n, j, j + 1, TOK_PREPROC);
            j++;
        }
        while (j < len && line[j] == ' ') j++;

        /* A key is the text before the first colon that ends the line or is
         * followed by a space, before any # on the line. */
        int colon = -1;
        for (int k = j; k < len; k++) {
            if (line[k] == '#') break;
            if (line[k] == ':' && (k + 1 == len || line[k + 1] == ' ')) { colon = k; break; }
        }
        if (colon > j) {
            int ke = colon;
            while (ke > j && (line[ke - 1] == ' ' || line[ke - 1] == '\t')) ke--;
            n = add_span(spans, n, j, ke, TOK_PREPROC);
            j = colon + 1;
        }

        for (; j < len; j++) {
            if (line[j] == '#') {
                n = add_span(spans, n, j, len, TOK_COMMENT);
                return n;
            }
            if (line[j] == '"' || line[j] == '\'') {
                char q = line[j];
                int s = j; j++;
                while (j < len) {
                    if (q == '"' && line[j] == '\\' && j + 1 < len) { j += 2; continue; }
                    if (line[j] == q) {
                        if (q == '\'' && j + 1 < len && line[j + 1] == '\'') { j += 2; continue; }
                        j++; break;
                    }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_STRING);
                j--; continue;
            }
            int kl = 0;
            if (match_keyword(line, j, len, kw_yaml, &kl)) {
                n = add_span(spans, n, j, j + kl, TOK_KEYWORD);
                j += kl - 1;
            }
        }
        return n;
    }

    /* --- HTML / XML --- */
    if (current_lang == LANG_HTML) {
        int j = 0;
        int inside_comment = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;
        if (inside_comment) {
            const char *close = strstr(line, "-->");
            if (!close) return add_span(spans, n, 0, len, TOK_COMMENT);
            int ce = (int)(close - line) + 3;
            n = add_span(spans, n, 0, ce, TOK_COMMENT);
            j = ce;
        }
        for (; j < len; j++) {
            if (line[j] == '<' && j + 3 < len && strncmp(line + j, "<!--", 4) == 0) {
                int s = j; j += 4;
                while (j < len) {
                    if (line[j] == '-' && j + 2 < len && line[j + 1] == '-' && line[j + 2] == '>') {
                        j += 3; break;
                    }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_COMMENT);
                j--; continue;
            }
            if (line[j] == '<') {
                int s = j;
                /* <!DOCTYPE ...>, <?xml ... ?> and the like */
                if (j + 1 < len && (line[j + 1] == '!' || line[j + 1] == '?')) {
                    while (j < len && line[j] != '>') j++;
                    if (j < len) j++;
                    n = add_span(spans, n, s, j, TOK_PREPROC);
                    j--; continue;
                }
                /* The tag name, closing slash included in the tag. */
                int ns = j + 1;
                if (ns < len && line[ns] == '/') ns++;
                int ne = ns;
                while (ne < len && (isalnum((unsigned char)line[ne]) || line[ne] == '-'
                                    || line[ne] == ':' || line[ne] == '_')) ne++;
                if (ne > ns) n = add_span(spans, n, ns, ne, TOK_KEYWORD);
                /* Attribute values up to the closing bracket. */
                j = ne;
                while (j < len && line[j] != '>') {
                    if (line[j] == '"' || line[j] == '\'') {
                        char q = line[j];
                        int vs = j; j++;
                        while (j < len && line[j] != q) j++;
                        if (j < len) j++;
                        n = add_span(spans, n, vs, j, TOK_STRING);
                        continue;
                    }
                    j++;
                }
                j--; continue;
            }
            /* Entities: &amp; &lt; &#39; */
            if (line[j] == '&') {
                int s = j, k = j + 1;
                while (k < len && line[k] != ';' && k - s < 12) k++;
                if (k < len && line[k] == ';') {
                    n = add_span(spans, n, s, k + 1, TOK_PREPROC);
                    j = k;
                }
                continue;
            }
        }
        return n;
    }

    /* --- Go --- */
    if (current_lang == LANG_GO) {
        int j = 0;
        int inside_block_go = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;
        if (inside_block_go) {
            const char *close = strstr(line, "*/");
            if (!close) return add_span(spans, n, 0, len, TOK_COMMENT);
            int ce = (int)(close - line) + 2;
            n = add_span(spans, n, 0, ce, TOK_COMMENT);
            j = ce;
        }
        for (; j < len; j++) {
            if (line[j] == '/' && j + 1 < len && line[j + 1] == '/') {
                n = add_span(spans, n, j, len, TOK_COMMENT);
                return n;
            }
            if (line[j] == '/' && j + 1 < len && line[j + 1] == '*') {
                int s = j; j += 2;
                while (j < len) {
                    if (line[j] == '*' && j + 1 < len && line[j + 1] == '/') { j += 2; break; }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_COMMENT);
                j--; continue;
            }
            if (line[j] == '"' || line[j] == '\'' || line[j] == '`') {
                char q = line[j];
                int s = j; j++;
                while (j < len) {
                    if (q != '`' && line[j] == '\\' && j + 1 < len) { j += 2; continue; }
                    if (line[j] == q) { j++; break; }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_STRING);
                j--; continue;
            }
            int kl = 0;
            if (match_keyword(line, j, len, kw_go, &kl)) {
                n = add_span(spans, n, j, j + kl, TOK_KEYWORD);
                j += kl - 1;
            }
        }
        return n;
    }

    /* --- SQL --- */
    if (current_lang == LANG_SQL) {
        int j = 0;
        int inside_block_sql = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;
        if (inside_block_sql) {
            const char *close = strstr(line, "*/");
            if (!close) return add_span(spans, n, 0, len, TOK_COMMENT);
            int ce = (int)(close - line) + 2;
            n = add_span(spans, n, 0, ce, TOK_COMMENT);
            j = ce;
        }
        for (; j < len; j++) {
            if (line[j] == '-' && j + 1 < len && line[j + 1] == '-') {
                n = add_span(spans, n, j, len, TOK_COMMENT);
                return n;
            }
            if (line[j] == '/' && j + 1 < len && line[j + 1] == '*') {
                int s = j; j += 2;
                while (j < len) {
                    if (line[j] == '*' && j + 1 < len && line[j + 1] == '/') { j += 2; break; }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_COMMENT);
                j--; continue;
            }
            /* 'string', with '' for a quote inside it, and "identifier" */
            if (line[j] == '\'' || line[j] == '"') {
                char q = line[j];
                int s = j; j++;
                while (j < len) {
                    if (line[j] == q) {
                        if (j + 1 < len && line[j + 1] == q) { j += 2; continue; }
                        j++; break;
                    }
                    j++;
                }
                n = add_span(spans, n, s, j, TOK_STRING);
                j--; continue;
            }
            int kl = 0;
            if (match_keyword_ci(line, j, len, kw_sql, &kl)) {
                n = add_span(spans, n, j, j + kl, TOK_KEYWORD);
                j += kl - 1;
            }
        }
        return n;
    }

    /* --- C / C++ --- */
    /* block-comment state carried in from syntax_scan */
    int inside_block = (in_block && line_idx < in_block_cap) ? in_block[line_idx] : 0;

    /* leading whitespace  always normal */
    int j = 0;
    while (j < len && (line[j]==' '||line[j]=='\t')) j++;

    /* preprocessor directive: # as first non-whitespace token */
    if (j < len && line[j] == '#' && !inside_block) {
        return add_span(spans, n, j, len, TOK_PREPROC);
    }

    /* if whole line is inside a block comment */
    if (inside_block) {
        /* scan for closing */
        const char *close = strstr(line, "*/");
        if (!close) return add_span(spans, n, 0, len, TOK_COMMENT);
        int close_end = (int)(close - line) + 2;
        n = add_span(spans, n, 0, close_end, TOK_COMMENT);
        inside_block = 0;
        j = close_end;
    }

    for (; j < len; j++) {
        /* block comment open */
        if (line[j]=='/' && j+1<len && line[j+1]=='*') {
            int s = j;
            j += 2;
            while (j < len) {
                if (line[j]=='*' && j+1<len && line[j+1]=='/') { j+=2; break; }
                j++;
            }
            n = add_span(spans, n, s, j, TOK_COMMENT);
            j--; continue;
        }
        /* line comment */
        if (line[j]=='/' && j+1<len && line[j+1]=='/') {
            n = add_span(spans, n, j, len, TOK_COMMENT);
            return n;
        }
        /* char literal */
        if (line[j]=='\'') {
            int s=j; j++;
            while(j<len){if(line[j]=='\\'){j+=2;continue;}if(line[j]=='\''){j++;break;}j++;}
            n=add_span(spans,n,s,j,TOK_STRING); j--; continue;
        }
        /* string literal */
        if (line[j]=='"') {
            int s=j; j++;
            while(j<len){if(line[j]=='\\'){j+=2;continue;}if(line[j]=='"'){j++;break;}j++;}
            n=add_span(spans,n,s,j,TOK_STRING); j--; continue;
        }
        /* keyword */
        int kl=0;
        if(match_keyword(line,j,len,kw_c,&kl)){
            n=add_span(spans,n,j,j+kl,TOK_KEYWORD); j+=kl-1; continue;
        }
    }
    return n;
}
