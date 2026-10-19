/*
 * autosync.c — unattended save sync over WebDAV (Checkpoint script, 3DS)
 *
 * Keeps chosen titles' saves the same on several consoles through one WebDAV
 * server (`rclone serve webdav`, Nextcloud, ...). It is meant to run on its own
 * at launch: put "autorun": "autosync.c" in /3ds/Checkpoint/config.json and
 * Checkpoint starts it once the title list has loaded, then leaves when it is
 * done (see the root README, "Configuration"). It also runs by hand from the
 * Scripts menu, with the same transcript and a summary dialog at the end.
 *
 * Setup, all paths relative to app_root() ("/3ds/Checkpoint"):
 *   config/autosync.json  {"name": "o2ds", "all": true, "extdata": false}
 *                         name    this console's label, used in conflict files
 *                         all     true = every installed title with a save
 *                                 (game cards left out); the default when
 *                                 there is no titles list
 *                         extdata true = sync extdata too, same rules (a
 *                                 title with extdata and no save, such as
 *                                 Fantasy Life, always has its extdata synced)
 *                         titles  optional: only these 16-hex title ids
 *                         wins    optional title ids whose save on THIS
 *                                 console always wins a merge (see below)
 *   config/webdav.json    {"url": "...", "user": "...", "password": "..."}
 *                         read once, sealed into config/webdav.vault (tied to
 *                         this console), then deleted: the same credential
 *                         store webdav.c uses, so either script sets it up.
 *                         A vault with a passphrase cannot run unattended.
 *
 * Server layout:  <url>/Checkpoint/autosync/<TID>/save.zip, save.sha,
 *                 extdata.zip, extdata.sha, and on a conflict
 *                 <save|extdata>-conflict-<other>-<unixtime>.zip
 *                 A .sha is five lines, from the console that pushed: the
 *                 fingerprint, its name (<other>, "server" when absent), the
 *                 title's last played and its play time there, and that
 *                 console's clock when it pushed (minutes, see below).
 *                 Readers take what is there; a missing line is 0.
 *                 <url>/Checkpoint/autosync/index.txt: one line per .sha,
 *                 "<TID> <kind> <sha> <name> <last> <play> <clock>", read once
 *                 at the start. A title whose line holds what state.txt
 *                 recorded, and whose save is unchanged, fetches nothing; any
 *                 other asks for its .sha, which stays the authority. Every
 *                 .sha written updates its line (GET, replace, PUT). No index,
 *                 or an unusable one: every title asks, and the run writes a
 *                 whole index from what it read.
 * On SD:          autosync/state.txt, one "<TID> <kind> <sha> <last played>"
 *                 line per entry (an old line without the 4th field reads 0);
 *                 autosync/tmp.zip while a transfer runs; the backup folder
 *                 "autosync" under each title's own backup folder.
 *
 * A fingerprint is title_fingerprint(): SHA-256 over the live archive, the
 * same on every console for the same content. Per title and kind, with L = the
 * fingerprint now, S = the one recorded here at the last sync, R = the one on
 * the server:
 *   L = S, R = S or none      nothing
 *   L = S, R changed          pull: keep this save as backup "autosync-previous",
 *                             download, restore, record the result
 *   L changed, R = S or none  push: backup, zip, upload zip, then sha
 *   L changed, R = L          record L (the same play happened elsewhere)
 *   L changed, R otherwise    merge, judged (below)
 *   no S, R none              push
 *   no S, R = L               record L
 *   no S, no local save       pull
 *   no S, R otherwise         merge, judged (below)
 *
 * A merge is judged by the console's Activity Log (playlog_load). At a
 * title's first sync on a console, the larger play time wins (a game just
 * started for the first time never beats a real save). Later merges, where
 * both consoles changed the title since the last sync, go to the copy last
 * played more recently, as long as the two consoles' clocks agree within a
 * day (line 5 of the .sha); otherwise, or when that is equal or unknown, the
 * larger play time. Recorded play beats none; still tied, the server. A
 * title in "wins" is always this console's. This console wins: conflict, i.e. keep the server's copy as a
 * conflict zip (MOVE, or GET + PUT if the server refuses), then push this
 * console's as the main one; the other console pulls it at its next sync.
 * The server wins: keep this console's save as the Checkpoint backup
 * "autosync-replaced", then pull. Nothing flips back later.
 *
 * Minutes are the Activity Log's: since 2000-01-01 00:00 on the console clock,
 * which has no time zone; set both consoles' clocks right. When a title's last played is what state.txt
 * recorded, it has not run since the last sync, so its save is not
 * fingerprinted again (L = S); the server is still asked. Unchanged titles are
 * only counted in the summary.
 *
 * Exit value: 0 all done (conflicts included: the judge settles them and
 * keeps the losing copy), 1 a title failed (or the setup is missing), 3 no
 * usable credentials. "skipped" in the summary counts
 * every entry that moved nothing: unchanged, recorded, not installed here.
 */

#include <checkpoint.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* buffer sizes (macros, so picoc's array bounds stay literal) */
#define URLN    512  /* the base URL */
#define USERN   128
#define PWN     128
#define AUTHN   512  /* "Authorization: Basic " + base64(user:password) */
#define URLBUFN 1024 /* a built request URL */
#define PATHN   512
#define NAMEN   64   /* this console's label */
#define SHAN    65   /* 64 hex digits + terminator */
#define LINEN   112  /* one state line, "<TID> <kind> <sha> <last>" is 94 */
#define VAULTN  1024 /* the vault's JSON document */
#define PASSN   65   /* passphrase, terminator included (gui_keyboard) */
#define MAXT    128  /* titles per run */
#define MAXST   256  /* state lines, and server index lines */
#define IDXN    192  /* one index line: "<TID> <kind> <sha> <name> <last> <play> <now>" */

char g_base[URLN]; /* never a trailing '/' */
char g_user[USERN];
char g_pw[PWN];
char g_auth[AUTHN];
char g_pass[PASSN];

char g_vault_path[PATHN]; /* <root>/config/webdav.vault  */
char g_plain_path[PATHN]; /* <root>/config/webdav.json   */
char g_conf_path[PATHN];  /* <root>/config/autosync.json */
char g_work_dir[PATHN];   /* <root>/autosync             */
char g_state_path[PATHN]; /* <root>/autosync/state.txt   */
char g_tmp_zip[PATHN];    /* <root>/autosync/tmp.zip     */

char g_name[NAMEN];
int g_unattended;
int g_all;
int g_extdata;
int g_remote_ready; /* Checkpoint/ and Checkpoint/autosync/ exist on the server */

char* g_titles[MAXT]; /* strdup'd 16-hex ids, upper case */
int g_ntitles;
char* g_wins[MAXT]; /* same form: this console's save wins the first sync */
int g_nwins;
char* g_state[MAXST]; /* strdup'd state lines */
int g_nstate;

/* The server index, Checkpoint/autosync/index.txt, as read at the start of the
 * run. g_index_state: 1 usable, 0 missing or unusable (rebuilt at the end
 * from g_learn), -1 the server could not be asked. */
char* g_index[MAXST];
int g_nindex;
int g_index_state;
char* g_learn[MAXST]; /* what this run read or wrote of each .sha, as index lines */
int g_nlearn;

int g_pushed;
int g_pulled;
int g_conflicts;
int g_skipped;
int g_failed;
int g_notplayed; /* not fingerprinted: not played since the last sync */
int g_refreshed; /* .sha rewritten only to add the play data */

void init_globals(void)
{
    /* picoc does not promise zeroed globals */
    char* root = app_root();
    g_base[0]      = '\0';
    g_user[0]      = '\0';
    g_pw[0]        = '\0';
    g_auth[0]      = '\0';
    g_pass[0]      = '\0';
    g_name[0]      = '\0';
    g_all          = 0;
    g_extdata      = 0;
    g_remote_ready = 0;
    g_ntitles      = 0;
    g_nwins        = 0;
    g_nstate       = 0;
    g_nindex       = 0;
    g_index_state  = -1;
    g_nlearn       = 0;
    g_pushed       = 0;
    g_pulled       = 0;
    g_conflicts    = 0;
    g_skipped      = 0;
    g_failed       = 0;
    g_notplayed    = 0;
    g_refreshed    = 0;
    sprintf(g_vault_path, "%s/config/webdav.vault", root);
    sprintf(g_plain_path, "%s/config/webdav.json", root);
    sprintf(g_conf_path, "%s/config/autosync.json", root);
    sprintf(g_work_dir, "%s/autosync", root);
    sprintf(g_state_path, "%s/autosync/state.txt", root);
    sprintf(g_tmp_zip, "%s/autosync/tmp.zip", root);
    free(root);
}

/* ---- helpers (slurp_n, jget, json_append, b64_encode, url_add and
 * collection_url are copied from webdav.c) -------------------------------- */

/* Read a whole SD file into a malloc'd buffer, NUL-terminated one byte past the
 * end. *size gets the byte count (the vault is binary). NULL on error. */
char* slurp_n(char* path, int* size)
{
    size[0] = 0;
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    int bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (bytes <= 0) {
        fclose(f);
        return NULL;
    }
    char* buf = malloc(bytes + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    int got = fread(buf, 1, bytes, f);
    fclose(f);
    buf[got] = '\0';
    size[0]  = got;
    return buf;
}

char* slurp(char* path)
{
    int n = 0;
    return slurp_n(path, &n);
}

/* String member `key` of object `o` into dest[size]; "" when absent or not a
 * string. Never calls a getter that would fail the run. */
void jget(struct JSON* o, char* key, char* dest, int size)
{
    dest[0] = '\0';
    if (!json_is_object(o) || !json_object_contains(o, key)) {
        return;
    }
    struct JSON* e = json_object_element(o, key);
    if (!json_is_string(e)) {
        return;
    }
    char* s = json_get_string(e);
    strncpy(dest, s, size - 1);
    dest[size - 1] = '\0';
    free(s);
}

/* Boolean member `key` of object `o`; 0 when absent or not a boolean. */
int jbool(struct JSON* o, char* key)
{
    if (!json_object_contains(o, key)) {
        return 0;
    }
    struct JSON* e = json_object_element(o, key);
    if (!json_is_bool(e)) {
        return 0;
    }
    return json_get_bool(e);
}

/* Append the verbatim `raw`, then `value` JSON-escaped, to `dst`; 0 rather
 * than truncating when it would not fit `limit` bytes. */
int json_append(char* dst, char* raw, char* value, int limit)
{
    int j = strlen(dst);
    int i = 0;
    while (raw[i] != '\0') {
        if (j + 1 >= limit) {
            return 0;
        }
        dst[j] = raw[i];
        j      = j + 1;
        i      = i + 1;
    }
    i = 0;
    while (value[i] != '\0') {
        char c   = value[i];
        int need = 1;
        if (c == '\\' || c == '"') {
            need = 2;
        }
        if (j + need >= limit) {
            return 0;
        }
        if (need == 2) {
            dst[j] = '\\';
            j      = j + 1;
        }
        if (c == '\n' || c == '\r' || c == '\t') {
            dst[j] = ' ';
        }
        else {
            dst[j] = c;
        }
        j = j + 1;
        i = i + 1;
    }
    dst[j] = '\0';
    return 1;
}

/* base64 of `src` into dst[size], for HTTP Basic. */
void b64_encode(char* src, char* dst, int size)
{
    char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int n     = strlen(src);
    int i     = 0;
    int j     = 0;
    while (i < n) {
        int b0   = src[i] & 0xFF;
        int b1   = 0;
        int b2   = 0;
        int have = 1;
        if (i + 1 < n) {
            b1   = src[i + 1] & 0xFF;
            have = 2;
        }
        if (i + 2 < n) {
            b2   = src[i + 2] & 0xFF;
            have = 3;
        }
        if (j + 4 >= size) {
            break;
        }
        dst[j] = tbl[(b0 >> 2) & 0x3F];
        j      = j + 1;
        dst[j] = tbl[((b0 << 4) | (b1 >> 4)) & 0x3F];
        j      = j + 1;
        if (have > 1) {
            dst[j] = tbl[((b1 << 2) | (b2 >> 6)) & 0x3F];
        }
        else {
            dst[j] = '=';
        }
        j = j + 1;
        if (have > 2) {
            dst[j] = tbl[b2 & 0x3F];
        }
        else {
            dst[j] = '=';
        }
        j = j + 1;
        i = i + 3;
    }
    dst[j] = '\0';
}

/* Append one percent-encoded path segment to the URL in `dst`; 0 (and `dst`
 * untouched) if it would not fit `limit` bytes. */
int url_add(char* dst, char* segment, int limit)
{
    char* enc = url_encode(segment);
    int have  = strlen(dst);
    int ok    = 0;
    if (have + 1 + strlen(enc) + 1 <= limit) {
        dst[have]     = '/';
        dst[have + 1] = '\0';
        strcat(dst, enc);
        ok = 1;
    }
    free(enc);
    return ok;
}

/* `url` with the trailing '/' a collection is named with, into dst
 * (URLBUFN + 1 bytes). */
void collection_url(char* url, char* dst)
{
    strncpy(dst, url, URLBUFN - 1);
    dst[URLBUFN - 1] = '\0';
    int n = strlen(dst);
    if (n == 0 || dst[n - 1] != '/') {
        dst[n]     = '/';
        dst[n + 1] = '\0';
    }
}

/* Is s[0..63] a 64-digit hex string? */
int is_hex64(char* s)
{
    int i;
    for (i = 0; i < 64; i++) {
        if (s[i] == '\0' || !isxdigit(s[i])) {
            return 0;
        }
    }
    return 1;
}

/* The decimal number starting at s[i]; 0 if there is none. */
int num_at(char* s, int i)
{
    int n = 0;
    while (s[i] >= '0' && s[i] <= '9') {
        n = n * 10 + (s[i] - '0');
        i = i + 1;
    }
    return n;
}

/* Activity Log minutes as "2026-10-17 20:14" into dst[24], "unknown" for 0.
 * The date is worked out here (days to a civil date, H. Hinnant's method)
 * rather than with gmtime: time_t is 64 bits on the console and the
 * interpreter's is an int. */
void minutes_text(int m, char* dst)
{
    if (m <= 0) {
        strcpy(dst, "unknown");
        return;
    }
    int z   = m / 1440 + 730425; /* days since 0000-03-01 */
    int era = z / 146097;
    int doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp  = (5 * doy + 2) / 153;
    int d   = doy - (153 * mp + 2) / 5 + 1;
    int mo  = mp < 10 ? mp + 3 : mp - 9;
    int y   = yoe + era * 400 + (mo <= 2 ? 1 : 0);
    sprintf(dst, "%04d-%02d-%02d %02d:%02d", y, mo, d, (m % 1440) / 60, m % 60);
}

/* One line per title and kind, the transcript's whole record of the run. */
void report(char* tid, int kind, char* action)
{
    char line[384];
    if (kind) {
        sprintf(line, "%s extdata: %s", tid, action);
    }
    else {
        sprintf(line, "%s save: %s", tid, action);
    }
    script_log(line);
}

/* ---- setup -------------------------------------------------------------- */

/* The 16-hex ids in array `key` of `root` into out[], upper case, at most
 * MAXT. Returns how many. */
int load_ids(struct JSON* root, char* key, char** out)
{
    int count = 0;
    if (!json_object_contains(root, key)) {
        return 0;
    }
    struct JSON* list = json_object_element(root, key);
    if (!json_is_array(list)) {
        return 0;
    }
    int n = json_array_size(list);
    int i;
    for (i = 0; i < n && count < MAXT; i++) {
        struct JSON* item = json_array_element(list, i);
        if (json_is_string(item)) {
            char* s = json_get_string(item);
            if (strlen(s) == 16) {
                int k;
                for (k = 0; k < 16; k++) {
                    s[k] = toupper(s[k]);
                }
                out[count] = s;
                count      = count + 1;
            }
            else {
                script_log("ignoring a title id that is not 16 hex digits");
                free(s);
            }
        }
    }
    return count;
}

/* config/autosync.json into g_name / g_titles / g_wins / g_all / g_extdata.
 * 1 ok. */
int config_load(void)
{
    char* raw = slurp(g_conf_path);
    if (raw == NULL) {
        script_log("config/autosync.json is missing");
        return 0;
    }
    struct JSON* root = json_new();
    json_parse(root, raw);
    free(raw);
    if (!json_is_valid(root) || !json_is_object(root)) {
        json_delete(root);
        script_log("config/autosync.json is not a JSON object");
        return 0;
    }
    jget(root, "name", g_name, NAMEN);
    if (g_name[0] == '\0') {
        strcpy(g_name, "3ds");
    }
    /* one word of safe characters: it ends up in file names and in the index */
    int c;
    for (c = 0; g_name[c] != '\0'; c++) {
        if (!isalnum(g_name[c]) && g_name[c] != '-' && g_name[c] != '_' && g_name[c] != '.') {
            g_name[c] = '_';
        }
    }
    g_extdata = jbool(root, "extdata");
    g_ntitles = load_ids(root, "titles", g_titles);
    g_nwins   = load_ids(root, "wins", g_wins);
    /* without a titles list, "all" is the default */
    g_all = g_ntitles == 0;
    if (json_object_contains(root, "all")) {
        g_all = jbool(root, "all");
    }
    json_delete(root);
    return 1;
}

/* Trim the base URL and insist on a scheme. 1 if usable. */
int normalize_base(void)
{
    int n = strlen(g_base);
    while (n > 0 && (g_base[n - 1] == '/' || g_base[n - 1] == ' ')) {
        n         = n - 1;
        g_base[n] = '\0';
    }
    if (strncmp(g_base, "http://", 7) != 0 && strncmp(g_base, "https://", 8) != 0) {
        script_log("the server URL has no http:// or https:// scheme");
        return 0;
    }
    return 1;
}

/* Open config/webdav.vault (raw, n bytes; freed here) into g_base / g_user /
 * g_pw. A passphrase is asked for only when someone is there to type it. */
int vault_open(char* raw, int n)
{
    char line[96];
    int needs = seal_needs_passphrase(raw, n);
    if (needs < 0) {
        free(raw);
        script_log("config/webdav.vault is damaged; delete it and drop a webdav.json");
        return 0;
    }
    g_pass[0] = '\0';
    if (needs == 1) {
        if (g_unattended) {
            free(raw);
            script_log("the vault has a passphrase, which an unattended run cannot ask for");
            return 0;
        }
        gui_keyboard(g_pass, "WebDAV passphrase", PASSN);
        if (g_pass[0] == '\0') {
            free(raw);
            script_log("cancelled at the passphrase prompt");
            return 0;
        }
    }
    char* json = NULL;
    int jn     = 0;
    int rc     = device_unseal(raw, n, g_pass, &json, &jn);
    free(raw);
    if (rc != 0) {
        /* -5: wrong passphrase, or a vault sealed on another console */
        sprintf(line, "the vault would not open (%d)", rc);
        script_log(line);
        return 0;
    }
    struct JSON* v = json_new();
    json_parse(v, json);
    free(json);
    jget(v, "url", g_base, URLN);
    jget(v, "user", g_user, USERN);
    jget(v, "password", g_pw, PWN);
    json_delete(v);
    if (g_base[0] == '\0') {
        script_log("the vault opened but carries no url");
        return 0;
    }
    return normalize_base();
}

/* config/webdav.json into g_base / g_user / g_pw. 1 when it carried a URL. */
int import_plain(void)
{
    char* raw = slurp(g_plain_path);
    if (raw == NULL) {
        return 0;
    }
    struct JSON* root = json_new();
    json_parse(root, raw);
    free(raw);
    if (!json_is_valid(root) || !json_is_object(root)) {
        json_delete(root);
        script_log("config/webdav.json is not valid JSON");
        return 0;
    }
    jget(root, "url", g_base, URLN);
    jget(root, "user", g_user, USERN);
    jget(root, "password", g_pw, PWN);
    json_delete(root);
    return g_base[0] != '\0';
}

/* Seal the details just imported into config/webdav.vault, without a
 * passphrase (an unattended run could never type one), and delete the
 * plaintext once the vault is on the card. A failed seal keeps the plaintext
 * and still lets this run go ahead. */
void vault_seal(void)
{
    char json[VAULTN];
    strcpy(json, "{");
    int ok = json_append(json, "\"url\":\"", g_base, VAULTN);
    ok     = ok && json_append(json, "\",\"user\":\"", g_user, VAULTN);
    ok     = ok && json_append(json, "\",\"password\":\"", g_pw, VAULTN);
    ok     = ok && json_append(json, "\"}", "", VAULTN);
    if (!ok) {
        script_log("the server details are too long for the vault; webdav.json kept");
        return;
    }
    char* blob = NULL;
    int bn     = 0;
    int rc     = device_seal(json, strlen(json), "", &blob, &bn);
    if (rc != 0) {
        script_log("device_seal failed; webdav.json kept");
        return;
    }
    FILE* f = fopen(g_vault_path, "wb");
    if (f == NULL) {
        free(blob);
        script_log("could not write config/webdav.vault; webdav.json kept");
        return;
    }
    int wrote = fwrite(blob, 1, bn, f);
    fclose(f);
    free(blob);
    if (wrote != bn) {
        remove(g_vault_path);
        script_log("config/webdav.vault was written short; webdav.json kept");
        return;
    }
    remove(g_plain_path);
    script_log("server details sealed into config/webdav.vault, webdav.json deleted");
}

/* 1 when g_base / g_user / g_pw are usable: the vault, else the plaintext
 * bootstrap file (sealed on the way in). */
int load_creds(void)
{
    int n = 0;
    char* raw;
    /* a config/webdav.json on the card wins over the vault: dropping one is
     * how a console moves to a new server (it is sealed, then deleted) */
    if (import_plain()) {
        if (!normalize_base()) {
            return 0;
        }
        vault_seal();
        return 1;
    }
    raw = slurp_n(g_vault_path, &n);
    if (raw != NULL) {
        return vault_open(raw, n);
    }
    script_log("no server details: put url/user/password in config/webdav.json");
    return 0;
}

void build_auth(void)
{
    char pair[USERN + PWN + 2];
    char enc[AUTHN];
    sprintf(pair, "%s:%s", g_user, g_pw);
    b64_encode(pair, enc, AUTHN);
    sprintf(g_auth, "Authorization: Basic %s", enc);
}

/* ---- webdav ------------------------------------------------------------- */

/* One request with the auth header (plus `extra`, "" for none) whose body is
 * not wanted. The HTTP status, or the binding's negative code. */
int dav_call(char* method, char* url, char* extra, char* body)
{
    char h[AUTHN + URLBUFN + 64];
    if (extra[0] != '\0') {
        sprintf(h, "%s\n%s", g_auth, extra);
    }
    else {
        strcpy(h, g_auth);
    }
    char* out = NULL;
    int n     = 0;
    int st    = web_request(method, url, h, body, strlen(body), &out, &n, NULL);
    if (out != NULL) {
        free(out);
    }
    return st;
}

/* Find-or-create the collection at `url` (405 = already there). 1 ok. */
int dav_mkcol(char* url)
{
    char col[URLBUFN + 1];
    char line[64];
    collection_url(url, col);
    int st = dav_call("MKCOL", col, "", "");
    if (st == 201 || st == 405 || st == 200 || st == 204) {
        return 1;
    }
    sprintf(line, "  MKCOL failed (%d)", st);
    script_log(line);
    return 0;
}

/* <url>/Checkpoint/autosync[/<tid>[/<file>]] into dst (URLBUFN). 1 ok. */
int remote_url(char* tid, char* file, char* dst)
{
    strncpy(dst, g_base, URLBUFN - 1);
    dst[URLBUFN - 1] = '\0';
    if (!url_add(dst, "Checkpoint", URLBUFN) || !url_add(dst, "autosync", URLBUFN)) {
        return 0;
    }
    if (tid[0] != '\0' && !url_add(dst, tid, URLBUFN)) {
        return 0;
    }
    if (file[0] != '\0' && !url_add(dst, file, URLBUFN)) {
        return 0;
    }
    return 1;
}

/* Create the server folders a first PUT for `tid` needs. The two shared
 * levels are made once per run, the title's own every time (cheap: 405); ""
 * stops at the shared levels (the index). */
int ensure_remote(char* tid)
{
    char url[URLBUFN];
    strncpy(url, g_base, URLBUFN - 1);
    url[URLBUFN - 1] = '\0';
    if (!url_add(url, "Checkpoint", URLBUFN)) {
        return 0;
    }
    if (!g_remote_ready && !dav_mkcol(url)) {
        return 0;
    }
    if (!url_add(url, "autosync", URLBUFN)) {
        return 0;
    }
    if (!g_remote_ready && !dav_mkcol(url)) {
        return 0;
    }
    g_remote_ready = 1;
    if (tid[0] == '\0') {
        return 1;
    }
    if (!url_add(url, tid, URLBUFN)) {
        return 0;
    }
    return dav_mkcol(url);
}

/* The server's fingerprint for (tid, kind) into dst, and into other[NAMEN]
 * the name of the console that uploaded it (line 2 of the .sha, "server" when
 * there is none). meta[0] / meta[1] get that console's last played and play
 * time (lines 3 and 4), meta[3] its clock when it pushed (line 5), each 0 when
 * absent, and meta[2] how many lines there were. 1 = there is one, 0 = none
 * yet (404), -1 = the server could not be asked. */
int remote_sha(char* tid, int kind, char* dst, char* other, int* meta)
{
    char url[URLBUFN];
    char line[64];
    char* file = "save.sha";
    if (kind) {
        file = "extdata.sha";
    }
    dst[0]  = '\0';
    meta[0] = 0;
    meta[1] = 0;
    meta[2] = 0;
    meta[3] = 0;
    strcpy(other, "server");
    if (!remote_url(tid, file, url)) {
        return -1;
    }
    char* out = NULL;
    int n     = 0;
    int st    = web_request("GET", url, g_auth, "", 0, &out, &n, NULL);
    if (st == 404) {
        if (out != NULL) {
            free(out);
        }
        return 0;
    }
    if (st != 200 || out == NULL || n < 64 || !is_hex64(out)) {
        if (out != NULL) {
            free(out);
        }
        sprintf(line, "  could not read %s (%d)", file, st);
        script_log(line);
        return -1;
    }
    strncpy(dst, out, 64);
    dst[64] = '\0';
    /* line 2, kept to characters that are safe in a file name */
    int i = 64;
    int j = 0;
    while (out[i] == '\r' || out[i] == '\n') {
        i = i + 1;
    }
    while (out[i] != '\0' && out[i] != '\r' && out[i] != '\n' && j < NAMEN - 1) {
        if (isalnum(out[i]) || out[i] == '-' || out[i] == '_' || out[i] == '.') {
            other[j] = out[i];
        }
        else {
            other[j] = '_';
        }
        i = i + 1;
        j = j + 1;
    }
    if (j > 0) {
        other[j] = '\0';
    }
    /* lines 3 to 5: where each line starts, then the number on it */
    int starts[5];
    int lines = 1;
    starts[0] = 0;
    i         = 0;
    while (out[i] != '\0' && lines < 5) {
        if (out[i] == '\n' && out[i + 1] != '\0') {
            starts[lines] = i + 1;
            lines         = lines + 1;
        }
        i = i + 1;
    }
    if (lines > 2) {
        meta[0] = num_at(out, starts[2]);
    }
    if (lines > 3) {
        meta[1] = num_at(out, starts[3]);
    }
    if (lines > 4) {
        meta[3] = num_at(out, starts[4]);
    }
    meta[2] = lines;
    free(out);
    return 1;
}

/* ---- lines: state.txt and the server index ----------------------------- */

/* The lines of `raw` long enough to hold "<TID> <kind> <sha>" (83 characters),
 * strdup'd into out[], at most MAXST. Any line ending works, and so does a
 * missing last one. Returns how many. */
int load_lines(char* raw, char** out)
{
    char line[IDXN];
    int n = 0;
    int i = 0;
    int j = 0;
    while (1) {
        char c = raw[i];
        if (c == '\n' || c == '\r' || c == '\0') {
            line[j] = '\0';
            if (j >= 83 && n < MAXST) {
                out[n] = strdup(line);
                n      = n + 1;
            }
            j = 0;
            if (c == '\0') {
                break;
            }
        }
        else if (j < IDXN - 1) {
            line[j] = c;
            j       = j + 1;
        }
        i = i + 1;
    }
    return n;
}

/* Index in lines[] of the line for (tid, kind), -1 if none. */
int line_find(char** lines, int n, char* tid, int kind)
{
    char key[24];
    int i;
    sprintf(key, "%s %d ", tid, kind);
    for (i = 0; i < n; i++) {
        if (strncmp(lines[i], key, 19) == 0) {
            return i;
        }
    }
    return -1;
}

/* The sha field of a line into dst[SHAN], "" if it is not one. */
void line_sha(char* line, char* dst)
{
    int k;
    for (k = 0; k < 64; k++) {
        dst[k] = line[19 + k];
    }
    dst[64] = '\0';
    if (!is_hex64(dst)) {
        dst[0] = '\0';
    }
}

/* How many space-separated fields `s` has. */
int field_count(char* s)
{
    int n  = 0;
    int in = 0;
    int i;
    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] == ' ') {
            in = 0;
        }
        else if (!in) {
            in = 1;
            n  = n + 1;
        }
    }
    return n;
}

/* The console clock now, in Activity Log minutes (since 2000-01-01). */
int now_minutes(void)
{
    return (time(NULL) - 946684800) / 60;
}

/* Keep only the lines of lines[] that carry a sha; returns the new count. */
int keep_valid(char** lines, int n)
{
    char sha[SHAN];
    int kept = 0;
    int i;
    for (i = 0; i < n; i++) {
        line_sha(lines[i], sha);
        if (sha[0] != '\0') {
            lines[kept] = lines[i];
            kept        = kept + 1;
        }
        else {
            free(lines[i]);
        }
    }
    return kept;
}

/* Replace or add the line for (tid, kind) in lines[] (n of them); returns
 * the new count. */
int line_put(char** lines, int n, char* tid, int kind, char* line)
{
    int k = line_find(lines, n, tid, kind);
    if (k >= 0) {
        free(lines[k]);
        lines[k] = strdup(line);
        return n;
    }
    if (n < MAXST) {
        lines[n] = strdup(line);
        n        = n + 1;
    }
    return n;
}

/* GET the server index into lines[]: the number of lines that carry a sha,
 * -1 when there is none (404), -2 when the server could not be asked. */
int index_get(char** lines)
{
    char url[URLBUFN];
    if (!remote_url("", "index.txt", url)) {
        return -2;
    }
    char* out = NULL;
    int n     = 0;
    int st    = web_request("GET", url, g_auth, "", 0, &out, &n, NULL);
    if (st != 200 || out == NULL) {
        if (out != NULL) {
            free(out);
        }
        if (st == 404) {
            return -1;
        }
        return -2;
    }
    int count = load_lines(out, lines);
    free(out);
    return keep_valid(lines, count);
}

/* PUT lines[] as the whole server index. 1 ok. */
int index_put(char** lines, int n)
{
    char url[URLBUFN];
    int i;
    if (!ensure_remote("") || !remote_url("", "index.txt", url)) {
        return 0;
    }
    char* body = malloc(n * (IDXN + 1) + 1);
    if (body == NULL) {
        return 0;
    }
    body[0] = '\0';
    for (i = 0; i < n; i++) {
        strcat(body, lines[i]);
        strcat(body, "\n");
    }
    int st = dav_call("PUT", url, "Content-Type: text/plain", body);
    free(body);
    return st == 200 || st == 201 || st == 204;
}

/* Read the index once, at the start of the run. */
void index_load(void)
{
    char line[96];
    int n = index_get(g_index);
    if (n == -2) {
        g_index_state = -1;
        script_log("server index unreadable: every title asks the server");
        return;
    }
    g_nindex      = n > 0 ? n : 0;
    g_index_state = g_nindex > 0 ? 1 : 0;
    if (g_index_state) {
        sprintf(line, "server index: %d entries", g_nindex);
    }
    else {
        strcpy(line, "no usable server index: every title asks the server, the index is rebuilt at the end");
    }
    script_log(line);
}

/* The index line for (tid, kind) is now `line`: GET the index, swap the line
 * in, PUT it back (one user, so a race with another console is accepted).
 * Without a usable index at the start, the end of the run writes it whole. */
void index_update(char* tid, int kind, char* line)
{
    char* lines[MAXST];
    int i;
    g_nlearn = line_put(g_learn, g_nlearn, tid, kind, line);
    if (g_index_state != 1) {
        return;
    }
    int n = index_get(lines);
    if (n == -2) {
        script_log("  the server index could not be read, so it was not updated");
        return;
    }
    if (n < 0) {
        n = 0;
    }
    n = line_put(lines, n, tid, kind, line);
    if (!index_put(lines, n)) {
        script_log("  the server index could not be written");
    }
    for (i = 0; i < n; i++) {
        free(lines[i]);
    }
}

/* What a GET of (tid, kind)'s .sha found: learnt for the end-of-run rebuild,
 * and put into the index if the index does not say the same. */
void index_seen(char* tid, int kind, char* remote, char* other, int* meta)
{
    char line[IDXN];
    sprintf(line, "%s %d %s %s %d %d %d", tid, kind, remote, other, meta[0], meta[1], meta[3]);
    int k = line_find(g_index, g_nindex, tid, kind);
    if (g_index_state == 1 && k >= 0 && strcmp(g_index[k], line) == 0) {
        g_nlearn = line_put(g_learn, g_nlearn, tid, kind, line);
        return;
    }
    index_update(tid, kind, line);
}

/* PUT the fingerprint for (tid, kind), then this console's name, the title's
 * last played and play time here and this console's clock, and the same
 * line into the server index. 1 ok. */
int put_sha(int idx, char* tid, int kind, char* sha)
{
    char url[URLBUFN];
    char body[SHAN + NAMEN + 48];
    char line[IDXN];
    char* file = "save.sha";
    if (kind) {
        file = "extdata.sha";
    }
    if (!remote_url(tid, file, url)) {
        return 0;
    }
    int last   = title_last_played(idx);
    int played = title_play_time(idx);
    int now    = now_minutes();
    sprintf(body, "%s\n%s\n%d\n%d\n%d\n", sha, g_name, last, played, now);
    int st = dav_call("PUT", url, "Content-Type: text/plain", body);
    if (st != 200 && st != 201 && st != 204) {
        return 0;
    }
    sprintf(line, "%s %d %s %s %d %d %d", tid, kind, sha, g_name, last, played, now);
    index_update(tid, kind, line);
    return 1;
}

/* Stream the SD file `path` to `url`. The HTTP status, or negative. */
int dav_put_file(char* path, char* url)
{
    char h[AUTHN + 64];
    sprintf(h, "%s\nContent-Type: application/zip", g_auth);
    char* out = NULL;
    int n     = 0;
    int st    = web_upload_file("PUT", url, h, path, &out, &n, NULL);
    if (out != NULL) {
        free(out);
    }
    return st;
}

/* GET `url` into the SD file `path`. The HTTP status, -10 when the file could
 * not be written. The body passes through memory: there is no
 * download-to-file binding. */
int dav_get_file(char* url, char* path)
{
    char* out = NULL;
    int n     = 0;
    int st    = web_request("GET", url, g_auth, "", 0, &out, &n, NULL);
    if (st != 200 || out == NULL || n <= 0) {
        if (out != NULL) {
            free(out);
        }
        if (st == 200) {
            return -10;
        }
        return st;
    }
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        free(out);
        return -10;
    }
    int wrote = fwrite(out, 1, n, f);
    fclose(f);
    free(out);
    if (wrote != n) {
        remove(path);
        return -10;
    }
    return 200;
}

/* ---- local state -------------------------------------------------------- */

void state_load(void)
{
    char* raw = slurp(g_state_path);
    if (raw == NULL) {
        return;
    }
    g_nstate = load_lines(raw, g_state);
    free(raw);
}

/* Rewritten whole after every change, so a power cut costs one entry at most:
 * a missing entry is "no state", which the rules treat safely. */
void state_save(void)
{
    FILE* f = fopen(g_state_path, "w");
    int i;
    if (f == NULL) {
        script_log("could not write autosync/state.txt");
        return;
    }
    for (i = 0; i < g_nstate; i++) {
        fprintf(f, "%s\n", g_state[i]);
    }
    fclose(f);
}

int state_find(char* tid, int kind)
{
    return line_find(g_state, g_nstate, tid, kind);
}

/* The recorded fingerprint for (tid, kind) into dst, "" if none. */
void state_get(char* tid, int kind, char* dst)
{
    int i  = state_find(tid, kind);
    dst[0] = '\0';
    if (i >= 0) {
        line_sha(g_state[i], dst);
    }
}

/* The last played recorded with (tid, kind) at its last sync, 0 if none (an
 * old line has no such field). */
int state_last(char* tid, int kind)
{
    int i = state_find(tid, kind);
    if (i < 0 || strlen(g_state[i]) < 85) {
        return 0;
    }
    return num_at(g_state[i], 84);
}

/* Record (tid, kind) as synced at `sha`, with the title's last played now. */
void state_set(int idx, char* tid, int kind, char* sha)
{
    char line[LINEN];
    int i = state_find(tid, kind);
    sprintf(line, "%s %d %s %d", tid, kind, sha, title_last_played(idx));
    if (i >= 0) {
        free(g_state[i]);
        g_state[i] = strdup(line);
    }
    else if (g_nstate < MAXST) {
        g_state[g_nstate] = strdup(line);
        g_nstate          = g_nstate + 1;
    }
    state_save();
}

/* ---- one title ---------------------------------------------------------- */

/* <title backup root>autosync into dst: where title_backup / title_restore
 * put and take the "autosync" backup. */
void backup_folder(int idx, int kind, char* dst)
{
    char* base = title_backup_path(idx, kind); /* trailing slash */
    sprintf(dst, "%sautosync", base);
    free(base);
}

/* Empty and remove an SD folder. read_directory does not say which entries
 * are folders, so a failed remove() is the sign of one. */
int rm_tree(char* dir)
{
    struct directory* d = read_directory(dir);
    int i;
    for (i = 0; i < d->count; i++) {
        if (remove(d->files[i]) != 0) {
            rm_tree(d->files[i]);
        }
    }
    delete_directory(d);
    return rmdir(dir);
}

/* Native backup into the "autosync" folder, zipped and PUT as <tid>/<file>.
 * 1 ok. */
int push_zip(int idx, char* tid, int kind, char* file)
{
    char folder[PATHN];
    char url[URLBUFN];
    char line[96];
    progress_note("backup");
    int rc = title_backup(idx, kind, "autosync");
    if (rc != 0) {
        sprintf(line, "  backup failed (%d)", rc);
        script_log(line);
        return 0;
    }
    backup_folder(idx, kind, folder);
    progress_note("zip");
    if (zip_dir(folder, g_tmp_zip) != 0) {
        remove(g_tmp_zip);
        script_log("  zip failed");
        return 0;
    }
    if (!ensure_remote(tid) || !remote_url(tid, file, url)) {
        remove(g_tmp_zip);
        script_log("  could not prepare the server folder");
        return 0;
    }
    int st = dav_put_file(g_tmp_zip, url);
    remove(g_tmp_zip);
    if (st != 200 && st != 201 && st != 204) {
        sprintf(line, "  upload rejected (%d)", st);
        script_log(line);
        return 0;
    }
    return 1;
}

void do_push(int idx, char* tid, int kind, char* local)
{
    char* file = "save.zip";
    if (kind) {
        file = "extdata.zip";
    }
    /* zip first, sha second: a run cut in between leaves the old sha up, so
     * nobody pulls a half-published save, and this console pushes again */
    if (!push_zip(idx, tid, kind, file)) {
        report(tid, kind, "FAILED (push)");
        g_failed = g_failed + 1;
        return;
    }
    if (!put_sha(idx, tid, kind, local)) {
        report(tid, kind, "FAILED (fingerprint upload)");
        g_failed = g_failed + 1;
        return;
    }
    state_set(idx, tid, kind, local);
    report(tid, kind, "pushed");
    g_pushed = g_pushed + 1;
}

/* Download, unpack and restore the server's copy. `done` is the action the
 * log line names on success. */
void do_pull(int idx, char* tid, int kind, char* remote, char* done)
{
    char url[URLBUFN];
    char folder[PATHN];
    char after[SHAN];
    char line[96];
    char* file = "save.zip";
    if (kind) {
        file = "extdata.zip";
    }
    progress_note("download");
    int st = -1;
    if (remote_url(tid, file, url)) {
        st = dav_get_file(url, g_tmp_zip);
    }
    if (st != 200) {
        sprintf(line, "FAILED (download %d)", st);
        report(tid, kind, line);
        g_failed = g_failed + 1;
        return;
    }
    backup_folder(idx, kind, folder);
    rm_tree(folder);
    if (sd_mkdirs(folder) != 0) {
        remove(g_tmp_zip);
        report(tid, kind, "FAILED (backup folder)");
        g_failed = g_failed + 1;
        return;
    }
    progress_note("unzip");
    int rc = unzip(g_tmp_zip, folder);
    remove(g_tmp_zip);
    if (rc != 0) {
        report(tid, kind, "FAILED (unzip)");
        g_failed = g_failed + 1;
        return;
    }
    progress_note("restore");
    rc = title_restore(idx, kind, "autosync");
    if (rc != 0) {
        sprintf(line, "FAILED (restore %d)", rc);
        report(tid, kind, line);
        g_failed = g_failed + 1;
        return;
    }
    char* fp = title_fingerprint(idx, kind);
    strncpy(after, fp, SHAN - 1);
    after[SHAN - 1] = '\0';
    free(fp);
    if (after[0] != '\0') {
        state_set(idx, tid, kind, after);
    }
    if (strcmp(after, remote) != 0) {
        char warn[256];
        sprintf(warn, "%s, WARNING: the restored save does not fingerprint as the server's", done);
        report(tid, kind, warn);
    }
    else {
        report(tid, kind, done);
    }
    g_pulled = g_pulled + 1;
}

/* Changed here and on the server since the last sync. The server's copy is
 * kept first, renamed to <kind>-conflict-<other>-<unixtime>.zip, and only then
 * is this console's copy pushed as the main one. */
void do_conflict(int idx, char* tid, int kind, char* local, char* other)
{
    char file[NAMEN + 64];
    char from[URLBUFN];
    char to[URLBUFN];
    char line[NAMEN * 2 + 256];
    char* zip = "save.zip";
    if (kind) {
        zip = "extdata.zip";
        sprintf(file, "extdata-conflict-%s-%d.zip", other, time(NULL));
    }
    else {
        sprintf(file, "save-conflict-%s-%d.zip", other, time(NULL));
    }
    if (!remote_url(tid, zip, from) || !remote_url(tid, file, to)) {
        report(tid, kind, "CONFLICT, and FAILED (the URL is too long); nothing changed");
        g_failed = g_failed + 1;
        return;
    }

    progress_note("keeping the server's copy");
    int kept = 1;
    sprintf(line, "Destination: %s\nOverwrite: F", to);
    int st = dav_call("MOVE", from, line, "");
    if (st != 201 && st != 204) {
        /* Refused: copy it under the new name by hand. A 404 means there is
         * no zip to keep (a run that moved it then failed to push), and the
         * push simply goes ahead. */
        sprintf(line, "  MOVE refused (%d), copying the server's copy instead", st);
        script_log(line);
        st = dav_get_file(from, g_tmp_zip);
        if (st == 200) {
            st = dav_put_file(g_tmp_zip, to);
            remove(g_tmp_zip);
        }
        if (st == 404) {
            kept = 0;
        }
        else if (st != 200 && st != 201 && st != 204) {
            sprintf(line, "CONFLICT, and FAILED to keep the server's copy (%d); nothing changed", st);
            report(tid, kind, line);
            g_failed = g_failed + 1;
            return;
        }
    }

    if (!push_zip(idx, tid, kind, zip) || !put_sha(idx, tid, kind, local)) {
        sprintf(line, "CONFLICT: the server's copy was kept as %s, but this console's copy FAILED to upload", file);
        report(tid, kind, line);
        g_failed = g_failed + 1;
        return;
    }
    state_set(idx, tid, kind, local);
    if (kept) {
        sprintf(line, "CONFLICT! The server's copy was kept as %s; this console's copy is now the main one, and the other console will pull it at its next sync", file);
    }
    else {
        strcpy(line, "CONFLICT! There was no server copy to keep; this console's copy is now the main one, and the other console will pull it at its next sync");
    }
    report(tid, kind, line);
    g_conflicts = g_conflicts + 1;
}

/* Local and server agree. A .sha from before the play data or the clock line
 * gets them added. */
void refresh(int idx, char* tid, int kind, char* local, int* meta)
{
    if (meta[2] >= 5) {
        return;
    }
    if (put_sha(idx, tid, kind, local)) {
        g_refreshed = g_refreshed + 1;
    }
    else {
        report(tid, kind, "FAILED (adding the play data to the server's fingerprint)");
        g_failed = g_failed + 1;
    }
}

void adopt(int idx, char* tid, int kind, char* local, int* meta)
{
    state_set(idx, tid, kind, local);
    report(tid, kind, "same as the server, recorded");
    g_skipped = g_skipped + 1;
    refresh(idx, tid, kind, local, meta);
}

/* Is `tid` in config "wins"? */
int wins(char* tid)
{
    int i;
    for (i = 0; i < g_nwins; i++) {
        if (strcmp(g_wins[i], tid) == 0) {
            return 1;
        }
    }
    return 0;
}

/* An ordinary pull over a save this console already has: keep that save
 * first as the backup "autosync-previous", so a wrong call is undone on the
 * console itself (restore that backup in Checkpoint; the next sync pushes
 * it). No backup, no pull. */
void pull_keeping(int idx, char* tid, int kind, char* remote)
{
    char line[96];
    progress_note("backup");
    int rc = title_backup(idx, kind, "autosync-previous");
    if (rc != 0) {
        sprintf(line, "FAILED (backup of this console's own save %d); nothing replaced", rc);
        report(tid, kind, line);
        g_failed = g_failed + 1;
        return;
    }
    do_pull(idx, tid, kind, remote, "pulled; the save it replaced is kept as backup 'autosync-previous'");
}

/* First sync of a title both sides already have, and the saves differ: the
 * server's copy wins. This console's own save is kept first as the backup
 * "autosync-replaced", which a pull leaves alone (it only empties
 * "autosync"); no backup, no pull. */
void take_server(int idx, char* tid, int kind, char* remote)
{
    char line[96];
    progress_note("backup");
    int rc = title_backup(idx, kind, "autosync-replaced");
    if (rc != 0) {
        sprintf(line, "FAILED (backup of this console's own save %d); nothing replaced", rc);
        report(tid, kind, line);
        g_failed = g_failed + 1;
        return;
    }
    do_pull(idx, tid, kind, remote, "took the server's copy; this console's own save is kept as backup 'autosync-replaced'");
}

/* Both sides changed, and differ: 1 when this console's copy should be the
 * main one. At a title's first sync here (first = 1) the question is which
 * copy holds more progress, so play time alone decides: a game just started
 * for the first time must never beat a real save. Later, when both consoles
 * changed it since the last sync, the newer last played wins (clocks
 * permitting), then the larger play time. Recorded play beats none; still
 * tied, the server. A title in "wins" is always this console's. The
 * judgement gets its own log line. */
int judge(int idx, char* tid, int kind, int* meta, int first)
{
    char here[24];
    char there[24];
    char clocks[64];
    char line[224];
    int last   = title_last_played(idx);
    int played = title_play_time(idx);
    int local  = 0;
    /* last played only means something when both clocks agree within a day */
    int skew = meta[3] - now_minutes();
    if (skew < 0) {
        skew = -skew;
    }
    clocks[0] = '\0';
    if (meta[3] <= 0) {
        strcpy(clocks, "the server's copy carries no clock; ");
    }
    else if (skew > 1440) {
        sprintf(clocks, "console clocks differ by %d days; ", skew / 1440);
    }
    if (wins(tid)) {
        strcpy(line, "judged by the wins list: this console's copy wins");
        local = 1;
    }
    else if (!first && clocks[0] == '\0' && last > 0 && meta[0] > 0 && last != meta[0]) {
        minutes_text(last, here);
        minutes_text(meta[0], there);
        sprintf(line, "judged by last played: here %s, server %s", here, there);
        local = last > meta[0];
    }
    else if (played != meta[1] && (played > 0 || meta[1] > 0)) {
        if (first) {
            clocks[0] = '\0'; /* first sync: play time by design, not for want of clocks */
            sprintf(line, "first sync, judged by play time: here %d min, server %d min", played, meta[1]);
        }
        else {
            sprintf(line, "%sjudged by play time: here %d min, server %d min", clocks, played, meta[1]);
        }
        local = played > meta[1];
    }
    else {
        minutes_text(last, here);
        minutes_text(meta[0], there);
        sprintf(line, "%sjudged a tie (last played here %s, server %s): the server's copy wins", clocks, here, there);
    }
    report(tid, kind, line);
    return local;
}

/* A merge: the judge decides which copy stays the main one. */
void merge(int idx, char* tid, int kind, char* local, char* remote, char* other, int* meta, int first)
{
    if (judge(idx, tid, kind, meta, first)) {
        do_conflict(idx, tid, kind, local, other);
    }
    else {
        take_server(idx, tid, kind, remote);
    }
}

/* The rules table in the header, for one title and kind. */
void sync_one(int idx, char* tid, int kind)
{
    char local[SHAN];
    char known[SHAN];
    char remote[SHAN];
    char other[NAMEN];
    char isha[SHAN];
    int meta[4];
    int has;
    if (kind) {
        has = title_has_extdata(idx);
    }
    else {
        has = title_has_save(idx);
    }

    local[0] = '\0';
    state_get(tid, kind, known);
    int seen = state_last(tid, kind);
    if (has && known[0] != '\0' && seen > 0 && title_last_played(idx) == seen) {
        /* not played since the last sync: the save is what was recorded */
        strcpy(local, known);
        g_notplayed = g_notplayed + 1;
    }
    else if (has) {
        progress_note("fingerprint");
        char* fp = title_fingerprint(idx, kind);
        strncpy(local, fp, SHAN - 1);
        local[SHAN - 1] = '\0';
        free(fp);
        if (local[0] == '\0') {
            if (g_all) {
                /* GBA VC, DSiWare...: not a file-level save */
                g_skipped = g_skipped + 1;
            }
            else {
                report(tid, kind, "FAILED (could not read the save)");
                g_failed = g_failed + 1;
            }
            return;
        }
    }
    /* The index answers for the server when it holds the line recorded here
     * and the save has not changed since: nothing to fetch. */
    if (g_index_state == 1) {
        int k = line_find(g_index, g_nindex, tid, kind);
        if (k < 0 && !has && known[0] == '\0') {
            g_skipped = g_skipped + 1;
            return;
        }
        if (k >= 0 && has && known[0] != '\0' && strcmp(local, known) == 0 && field_count(g_index[k]) >= 7) {
            line_sha(g_index[k], isha);
            if (strcmp(isha, known) == 0) {
                g_skipped = g_skipped + 1;
                if (seen != title_last_played(idx)) {
                    state_set(idx, tid, kind, known);
                }
                return;
            }
        }
    }
    if (remote_sha(tid, kind, remote, other, meta) < 0) {
        report(tid, kind, "FAILED (server)");
        g_failed = g_failed + 1;
        return;
    }
    if (remote[0] != '\0') {
        index_seen(tid, kind, remote, other, meta);
    }

    if (!has) {
        if (remote[0] != '\0') {
            do_pull(idx, tid, kind, remote, "pulled");
        }
        else {
            g_skipped = g_skipped + 1;
        }
        return;
    }

    if (known[0] != '\0') {
        if (strcmp(local, known) == 0) {
            if (remote[0] == '\0' || strcmp(remote, known) == 0) {
                g_skipped = g_skipped + 1;
                /* played but unchanged, or an old line: record when, so the
                 * next run can skip the fingerprint */
                if (seen != title_last_played(idx)) {
                    state_set(idx, tid, kind, known);
                }
                if (remote[0] != '\0') {
                    refresh(idx, tid, kind, local, meta);
                }
            }
            else {
                pull_keeping(idx, tid, kind, remote);
            }
        }
        else if (remote[0] == '\0' || strcmp(remote, known) == 0) {
            do_push(idx, tid, kind, local);
        }
        else if (strcmp(remote, local) == 0) {
            adopt(idx, tid, kind, local, meta);
        }
        else {
            merge(idx, tid, kind, local, remote, other, meta, 0);
        }
        return;
    }

    /* no state yet: the first sync of this title on this console */
    if (remote[0] == '\0') {
        do_push(idx, tid, kind, local);
    }
    else if (strcmp(local, remote) == 0) {
        adopt(idx, tid, kind, local, meta);
    }
    else {
        merge(idx, tid, kind, local, remote, other, meta, 1);
    }
}

/* "all": true replaces the list with every installed title that has a save
 * (or, with extdata, extdata). Game cards are left out: a card moves between
 * consoles with its save on it. */
/* Games only (title id 00040000...): a DLC (0004008C), an update or a
 * system title has no save of its own, and a DLC shares its game's extdata,
 * which would send the same archive up twice under two ids. */
int is_game_id(char* tid)
{
    return strncmp(tid, "00040000", 8) == 0;
}

int listed(char* tid)
{
    int i;
    for (i = 0; i < g_ntitles; i++) {
        if (strcmp(g_titles[i], tid) == 0) {
            return 1;
        }
    }
    return 0;
}

void collect_all(void)
{
    int n = titles_count();
    int idx;
    for (idx = 0; idx < n && g_ntitles < MAXT; idx++) {
        /* a title with extdata and no save keeps its save in extdata
         * (Fantasy Life), so it is synced whatever "extdata" says */
        int want = title_has_save(idx) || title_has_extdata(idx);
        if (want && !title_is_cart(idx)) {
            char* id = title_id(idx);
            if (is_game_id(id) && !listed(id)) {
                g_titles[g_ntitles] = id;
                g_ntitles           = g_ntitles + 1;
            }
            else {
                free(id);
            }
        }
    }
    if (g_ntitles == MAXT) {
        script_log("more titles than one run handles; only the first 128 are synced");
    }
}

int main(int argc, char** argv)
{
    char line[160];
    int i;

    init_globals();
    g_unattended = script_unattended();
    if (g_unattended) {
        script_log("autosync (unattended)");
    }
    else {
        script_log("autosync (from the Scripts menu)");
    }

    if (!config_load()) {
        if (!g_unattended) {
            gui_message("config/autosync.json is missing or\nnot valid JSON. See the header of\nautosync.c for what goes in it.");
        }
        return 1;
    }
    if (!load_creds()) {
        if (!g_unattended) {
            gui_message("No usable WebDAV details (the log\nsays why). To set the server up, put\n{\"url\":\"...\",\"user\":\"...\",\n\"password\":\"...\"} in\nconfig/webdav.json and run this again.");
        }
        return 3;
    }
    build_auth();
    sd_mkdirs(g_work_dir);
    state_load();
    int logged = playlog_load();
    if (logged < 0) {
        sprintf(line, "Activity Log unreadable (%d): merges go to the server, every save is fingerprinted", logged);
    }
    else {
        sprintf(line, "Activity Log: %d title(s)", logged);
    }
    script_log(line);
    index_load();

    if (g_all) {
        /* the list, if any, is replaced by the catalog */
        for (i = 0; i < g_ntitles; i++) {
            free(g_titles[i]);
        }
        g_ntitles = 0;
        collect_all();
    }
    sprintf(line, "console \"%s\", %d title(s), extdata %s", g_name, g_ntitles, g_extdata ? "on" : "off");
    script_log(line);

    progress_begin(0, "Titles", g_ntitles);
    for (i = 0; i < g_ntitles; i++) {
        int idx = -1;
        if (is_game_id(g_titles[i])) {
            idx = title_find(g_titles[i]);
        }
        if (idx < 0) {
            /* not installed on this console: nothing to say about it */
            g_skipped = g_skipped + 1;
        }
        else {
            char* name = title_name(idx);
            gui_status(name);
            progress_label(0, name);
            free(name);
            /* no save but extdata: the extdata is the save (Fantasy Life) */
            int saveless = !title_has_save(idx) && title_has_extdata(idx);
            if (!saveless && (g_all == 0 || title_has_save(idx))) {
                sync_one(idx, g_titles[i], 0);
            }
            if ((g_extdata || saveless) && (g_all == 0 || title_has_extdata(idx))) {
                sync_one(idx, g_titles[i], 1);
            }
        }
        progress_set(0, i + 1);
    }
    progress_end(0);
    progress_clear();

    /* no usable index at the start: write one from what this run learnt */
    if (g_index_state == 0) {
        if (index_put(g_learn, g_nlearn)) {
            sprintf(line, "server index written: %d entries", g_nlearn);
        }
        else {
            strcpy(line, "the server index could not be written");
        }
        script_log(line);
    }

    sprintf(line, "pushed %d, pulled %d, conflicts %d, skipped %d", g_pushed, g_pulled, g_conflicts, g_skipped);
    script_log(line);
    sprintf(line, "%d not played since last sync, play data added to %d", g_notplayed, g_refreshed);
    script_log(line);
    if (g_failed > 0) {
        sprintf(line, "failed %d (see the lines above)", g_failed);
        script_log(line);
    }
    if (!g_unattended) {
        if (g_failed > 0) {
            sprintf(line, "Pushed %d, pulled %d, conflicts %d,\nskipped %d, failed %d.", g_pushed, g_pulled, g_conflicts, g_skipped, g_failed);
        }
        else {
            sprintf(line, "Pushed %d, pulled %d, conflicts %d,\nskipped %d.", g_pushed, g_pulled, g_conflicts, g_skipped);
        }
        gui_message(line);
    }
    for (i = 0; i < g_ntitles; i++) {
        free(g_titles[i]);
    }
    for (i = 0; i < g_nwins; i++) {
        free(g_wins[i]);
    }
    for (i = 0; i < g_nstate; i++) {
        free(g_state[i]);
    }
    for (i = 0; i < g_nindex; i++) {
        free(g_index[i]);
    }
    for (i = 0; i < g_nlearn; i++) {
        free(g_learn[i]);
    }
    /* A conflict is settled by the judge and the losing copy is kept, so it
     * is a normal outcome: exit 0 and leave on its own like any clean run. */
    if (g_failed > 0) {
        return 1;
    }
    return 0;
}
