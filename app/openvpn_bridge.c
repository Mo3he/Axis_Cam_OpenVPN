// Copyright (C) 2026  Mo3he
// SPDX-License-Identifier: AGPL-3.0-or-later

/*
 * ACAP parameter bridge for the OpenVPN userspace client (lib/tun_probe). The
 * .ovpn profile is too large for axparameter, so it is uploaded via an embedded
 * HTTP server (manifest reverseProxy) and kept in localdata. Small settings use
 * axparameter, with /api/settings as a fallback where param.cgi is missing.
 */

#include <axsdk/axparameter.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

#include "param_lines.h"

#define APP_NAME    "OpenVPN_VPN"
#define APP_DIR     "/usr/local/packages/OpenVPN_VPN"
#define STATE_DIR   APP_DIR "/localdata"
#define OVPN_FILE   STATE_DIR "/client.ovpn"
#define CREDS_FILE  STATE_DIR "/creds.txt"
#define PORTS_FILE  STATE_DIR "/ports.conf"
#define STATUS_FILE APP_DIR "/html/status.json"
#define CLIENT_BIN  APP_DIR "/lib/tun_probe"
/* Localhost port for the embedded HTTP server. Must be unique per ACAP: several
 * of these VPN apps can run on the same device at once, and a shared port would
 * make one app's reverseProxy hit another app's server. Registry: Tailscale
 * 2201, ZeroTier 2202, WireGuard 2203, OpenVPN 2204. */
#define HTTP_PORT   2204

static pid_t client_pid = -1;
static guint reload_timer_id = 0;
static AXParameter *g_ax_handle = NULL;

static char *cfg_username   = NULL;
static char *cfg_password   = NULL;
static char *cfg_http_port  = NULL;
static char *cfg_socks_port = NULL;
static char *cfg_forward_ports = NULL;
static char *cfg_keepalive  = NULL;

static void cache_set(char **field, const char *value) {
    if (!value) return;
    free(*field);
    *field = strdup(value);
}

static const char *cache_get(char **field, const char *fallback) {
    return (*field && **field) ? *field : fallback;
}

/* ── child process management ────────────────────────────────────────────── */

static void stop_client(void) {
    if (client_pid <= 0) return;
    /* The client is a process-group leader; signal the whole group so its
     * netstack sidecar is killed too and never orphans (holding proxy ports). */
    kill(-client_pid, SIGTERM);
    kill(client_pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        int status;
        if (waitpid(client_pid, &status, WNOHANG) == client_pid) {
            kill(-client_pid, SIGKILL);
            client_pid = -1;
            return;
        }
        usleep(100000);
    }
    syslog(LOG_WARNING, "client did not exit in 3 s, sending SIGKILL");
    kill(-client_pid, SIGKILL);
    kill(client_pid, SIGKILL);
    waitpid(client_pid, NULL, 0);
    client_pid = -1;
}

static void start_client(void) {
    stop_client();
    pid_t pid = fork();
    if (pid < 0) {
        syslog(LOG_ERR, "fork failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        execl(CLIENT_BIN, "tun_probe", OVPN_FILE, CREDS_FILE, PORTS_FILE,
              STATUS_FILE, (char *)NULL);
        syslog(LOG_ERR, "execl %s failed: %s", CLIENT_BIN, strerror(errno));
        _exit(1);
    }
    client_pid = pid;
    syslog(LOG_INFO, "openvpn client started (pid %d)", client_pid);
}

static gboolean watchdog_cb(gpointer G_GNUC_UNUSED data) {
    if (client_pid > 0) {
        int status;
        if (waitpid(client_pid, &status, WNOHANG) == client_pid) {
            syslog(LOG_WARNING, "openvpn client exited (status %d), restarting",
                   WEXITSTATUS(status));
            client_pid = -1;
            start_client();
        }
    }
    return G_SOURCE_CONTINUE;
}

/* In-place upgrades don't always register new manifest params (param.cgi then
 * rejects the whole save); ax_parameter_add fails harmlessly if it exists. */
static void ensure_param(AXParameter *handle, const char *name, const char *def, const char *type) {
    GError *err = NULL;
    if (!ax_parameter_add(handle, name, def, type, &err)) {
        if (err) g_error_free(err);
        err = NULL;
        gchar *value = NULL;
        if (!ax_parameter_get(handle, name, &value, &err)) {
            syslog(LOG_WARNING, "setting %s is missing: %s", name, err ? err->message : "unknown");
            if (err) g_error_free(err);
        }
        g_free(value);
    }
}

/* ── config ──────────────────────────────────────────────────────────────── */

static void load_config_cache(AXParameter *handle) {
    GError *error = NULL;
    gchar *val = NULL;

#define LOAD(name, field)                                                    \
    val = NULL; error = NULL;                                                \
    if (ax_parameter_get(handle, name, &val, &error)) {                      \
        free(field); field = val ? strdup(val) : strdup("");                 \
        g_free(val); val = NULL;                                             \
    } else {                                                                 \
        if (error) { g_error_free(error); error = NULL; }                    \
    }

    LOAD("Username",      cfg_username)
    LOAD("Password",      cfg_password)
    LOAD("HttpProxyPort", cfg_http_port)
    LOAD("Socks5Port",    cfg_socks_port)
    LOAD("ForwardPorts",  cfg_forward_ports)
    LOAD("KeepAliveMinutes", cfg_keepalive)
#undef LOAD
}

/* Owner-only from creation; fchmod also tightens a file left by older builds. */
static FILE *fopen_private(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return NULL;
    fchmod(fd, 0600);
    FILE *f = fdopen(fd, "w");
    if (!f) close(fd);
    return f;
}

/* Never touches client.ovpn: only the upload endpoint writes it, so an uploaded
 * profile survives restarts. */
static void write_side_config(void) {
    mkdir(STATE_DIR, 0755);
    FILE *f = fopen_private(CREDS_FILE);
    if (f) {
        fprintf(f, "%s\n%s\n", cache_get(&cfg_username, ""),
                cache_get(&cfg_password, ""));
        fclose(f);
    }
    f = fopen(PORTS_FILE, "w");
    if (f) {
        fprintf(f, "HTTP_PORT=%s\nSOCKS_PORT=%s\nFORWARD_PORTS=%s\nKEEPALIVE_MINUTES=%s\n",
                cache_get(&cfg_http_port, "8080"),
                cache_get(&cfg_socks_port, "1080"),
                cache_get(&cfg_forward_ports, "80,443,554"),
                cache_get(&cfg_keepalive, "0"));
        fclose(f);
        chmod(PORTS_FILE, 0644);
    }
}

static gboolean debounced_restart(gpointer G_GNUC_UNUSED data) {
    reload_timer_id = 0;
    if (g_ax_handle) load_config_cache(g_ax_handle);
    write_side_config();
    syslog(LOG_INFO, "restarting openvpn client with new config");
    stop_client();
    start_client();
    return G_SOURCE_REMOVE;
}

static void schedule_restart(void) {
    if (reload_timer_id) g_source_remove(reload_timer_id);
    reload_timer_id = g_timeout_add(300, debounced_restart, NULL);
}

static void parameter_changed(const gchar *name, const gchar *value,
                              gpointer G_GNUC_UNUSED user_data) {
    const char *dot = strrchr(name, '.');
    const char *short_name = dot ? dot + 1 : name;
    syslog(LOG_INFO, "parameter changed: %s", short_name);
    if      (strcmp(short_name, "Username")      == 0) cache_set(&cfg_username,   value);
    else if (strcmp(short_name, "Password")      == 0) cache_set(&cfg_password,   value);
    else if (strcmp(short_name, "HttpProxyPort") == 0) cache_set(&cfg_http_port,  value);
    else if (strcmp(short_name, "Socks5Port")    == 0) cache_set(&cfg_socks_port, value);
    else if (strcmp(short_name, "ForwardPorts")  == 0) cache_set(&cfg_forward_ports, value);
    else if (strcmp(short_name, "KeepAliveMinutes") == 0) cache_set(&cfg_keepalive, value);
    schedule_restart();
}

/* ── embedded HTTP upload server (127.0.0.1:HTTP_PORT) ────────────────────── */
/* POST .../profile stores a raw .ovpn body; GET .../profile returns its size. */

static size_t http_content_length(const char *hdr, size_t hlen) {
    const char *key = "content-length:";
    size_t klen = strlen(key);
    for (size_t i = 0; i + klen <= hlen; i++) {
        if (g_ascii_strncasecmp(hdr + i, key, klen) == 0) {
            i += klen;
            while (i < hlen && (hdr[i] == ' ' || hdr[i] == '\t')) i++;
            return (size_t)strtoul(hdr + i, NULL, 10);
        }
    }
    return 0;
}

/* Required on every POST. HTML forms cannot set custom headers, and a
 * cross-origin fetch that does needs a CORS preflight, which the camera's web
 * server rejects, so other sites cannot change settings with an admin's
 * session. */
#define ACTION_HEADER "X-OpenVPN-Action"

static gboolean has_action_header(const char *headers, gsize length) {
    gchar *lower = g_ascii_strdown(headers, (gssize)length);
    gchar *wanted = g_ascii_strdown("\r\n" ACTION_HEADER ":", -1);
    gboolean found = strstr(lower, wanted) != NULL;
    g_free(wanted);
    g_free(lower);
    return found;
}

static void http_send(GOutputStream *out, const char *status,
                      const char *ctype, const char *body) {
    gchar *resp = g_strdup_printf(
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Connection: close\r\n\r\n%s",
        status, ctype, strlen(body), body);
    g_output_stream_write_all(out, resp, strlen(resp), NULL, NULL, NULL);
    g_free(resp);
}

static void write_profile_file(const char *body, size_t len) {
    mkdir(STATE_DIR, 0755);
    FILE *f = fopen_private(OVPN_FILE);
    if (!f) {
        syslog(LOG_ERR, "cannot write %s: %s", OVPN_FILE, strerror(errno));
        return;
    }
    fwrite(body, 1, len, f);
    fclose(f);
    syslog(LOG_INFO, "profile uploaded (%zu bytes) via http", len);
}

/* ── settings fallback for devices without param.cgi (GET/POST /api/settings) ── */

static const char *http_param_names[] = {
    "Username", "Password", "HttpProxyPort", "Socks5Port", "ForwardPorts", "KeepAliveMinutes"
};

static int http_is_known_param(const char *name) {
    for (size_t i = 0; i < G_N_ELEMENTS(http_param_names); i++)
        if (strcmp(name, http_param_names[i]) == 0) return 1;
    return 0;
}

static void http_cache_set_by_name(const char *name, const char *value) {
    if      (strcmp(name, "Username")      == 0) cache_set(&cfg_username,   value);
    else if (strcmp(name, "Password")      == 0) cache_set(&cfg_password,   value);
    else if (strcmp(name, "HttpProxyPort") == 0) cache_set(&cfg_http_port,  value);
    else if (strcmp(name, "Socks5Port")    == 0) cache_set(&cfg_socks_port, value);
    else if (strcmp(name, "ForwardPorts")  == 0) cache_set(&cfg_forward_ports, value);
    else if (strcmp(name, "KeepAliveMinutes") == 0) cache_set(&cfg_keepalive, value);
}

static void http_json_append_escaped(GString *out, const char *s) {
    for (const char *p = s; *p; p++) {
        switch (*p) {
            case '"':  g_string_append(out, "\\\""); break;
            case '\\': g_string_append(out, "\\\\"); break;
            case '\n': g_string_append(out, "\\n");  break;
            case '\r': g_string_append(out, "\\r");  break;
            case '\t': g_string_append(out, "\\t");  break;
            default:
                if ((unsigned char)*p < 0x20)
                    g_string_append_printf(out, "\\u%04x", (unsigned char)*p);
                else
                    g_string_append_c(out, *p);
        }
    }
}

static gchar *http_build_settings_json(void) {
    GString *out = g_string_new("{");
    for (size_t i = 0; i < G_N_ELEMENTS(http_param_names); i++) {
        gchar *val = NULL;
        GError *err = NULL;
        if (!g_ax_handle ||
            !ax_parameter_get(g_ax_handle, http_param_names[i], &val, &err)) {
            if (err) g_error_free(err);
            val = g_strdup("");
        }
        if (i) g_string_append_c(out, ',');
        /* The password is never sent back; PasswordSet says whether one is stored. */
        if (strcmp(http_param_names[i], "Password") == 0) {
            g_string_append_printf(out, "\"Password\":\"\",\"PasswordSet\":%s",
                                   (val && *val) ? "true" : "false");
            g_free(val);
            continue;
        }
        g_string_append_printf(out, "\"%s\":\"", http_param_names[i]);
        http_json_append_escaped(out, val ? val : "");
        g_string_append_c(out, '"');
        g_free(val);
    }
    g_string_append_c(out, '}');
    /* Copy out and fully free: g_string_free(out, FALSE) is inlined by newer glib
     * headers into g_string_free_and_steal(), absent on older runtimes. */
    gchar *json_result = g_strdup(out->str);
    g_string_free(out, TRUE);
    return json_result;
}

static gchar *http_url_decode(const char *s, size_t len) {
    GString *out = g_string_new(NULL);
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '+') {
            g_string_append_c(out, ' ');
        } else if (c == '%' && i + 2 < len &&
                   g_ascii_isxdigit(s[i + 1]) && g_ascii_isxdigit(s[i + 2])) {
            int hi = g_ascii_xdigit_value(s[i + 1]);
            int lo = g_ascii_xdigit_value(s[i + 2]);
            g_string_append_c(out, (char)((hi << 4) | lo));
            i += 2;
        } else {
            g_string_append_c(out, c);
        }
    }
    gchar *decoded = g_strdup(out->str);
    g_string_free(out, TRUE);
    return decoded;
}

/* Apply a urlencoded body of Name=value pairs. Returns the number applied; the
 * names that could not be saved are added to failed. */
static int http_apply_settings(const char *body, size_t len, GString *failed) {
    int applied = 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || body[i] == '&') {
            size_t seg_len = i - start;
            if (seg_len > 0) {
                const char *seg = body + start;
                const char *eq = memchr(seg, '=', seg_len);
                if (eq) {
                    size_t nlen = (size_t)(eq - seg);
                    gchar *name = g_strndup(seg, nlen);
                    gchar *value = http_url_decode(eq + 1, seg_len - nlen - 1);
                    gchar *clean = param_lines_clean(value);
                    if (clean) {
                        g_free(value);
                        value = clean;
                    }
                    if (http_is_known_param(name) && g_ax_handle) {
                        GError *err = NULL;
                        if (ax_parameter_set(g_ax_handle, name, value, TRUE, &err)) {
                            http_cache_set_by_name(name, value);
                            applied++;
                        } else {
                            syslog(LOG_WARNING, "http set %s failed: %s",
                                   name, err ? err->message : "unknown");
                            if (err) g_error_free(err);
                            g_string_append_printf(failed, "%s%s", failed->len ? ", " : "", name);
                        }
                    }
                    g_free(name);
                    g_free(value);
                }
            }
            start = i + 1;
        }
    }
    return applied;
}

static gboolean http_on_incoming(GSocketService *service G_GNUC_UNUSED,
                                 GSocketConnection *connection,
                                 GObject *source G_GNUC_UNUSED,
                                 gpointer user_data G_GNUC_UNUSED) {
    GInputStream  *in  = g_io_stream_get_input_stream(G_IO_STREAM(connection));
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));

    GString *req = g_string_new(NULL);
    char buf[4096];
    int have_headers = 0;
    size_t header_end = 0, content_length = 0;

    while (1) {
        gssize n = g_input_stream_read(in, buf, sizeof(buf), NULL, NULL);
        if (n <= 0) break;
        g_string_append_len(req, buf, n);
        if (!have_headers) {
            char *p = g_strstr_len(req->str, req->len, "\r\n\r\n");
            if (p) {
                have_headers = 1;
                header_end = (size_t)(p - req->str) + 4;
                content_length = http_content_length(req->str, header_end);
            }
        }
        if (have_headers && req->len - header_end >= content_length) break;
        if (req->len > 1048576) break;
    }

    int is_get = g_str_has_prefix(req->str, "GET ");
    int is_post = g_str_has_prefix(req->str, "POST ");
    int is_profile = 0;
    int is_settings = 0;
    const char *sp1 = strchr(req->str, ' ');
    if (sp1) {
        const char *path = sp1 + 1;
        const char *sp2 = strchr(path, ' ');
        size_t plen = sp2 ? (size_t)(sp2 - path) : strlen(path);
        const char *q = memchr(path, '?', plen);
        size_t mlen = q ? (size_t)(q - path) : plen;
        if (mlen >= 7 && g_ascii_strncasecmp(path + mlen - 7, "profile", 7) == 0)
            is_profile = 1;
        else if (mlen >= 8 && g_ascii_strncasecmp(path + mlen - 8, "settings", 8) == 0)
            is_settings = 1;
    }

    if (is_post && !has_action_header(req->str, (gsize)header_end)) {
        syslog(LOG_WARNING, "rejected POST without %s header", ACTION_HEADER);
        http_send(out, "403 Forbidden", "application/json",
                  "{\"error\":\"missing " ACTION_HEADER " header\"}");
    } else if (is_profile && is_post) {
        const char *body = req->str + header_end;
        size_t body_len = req->len - header_end;
        if (body_len > content_length) body_len = content_length;
        write_profile_file(body, body_len);
        schedule_restart();
        http_send(out, "200 OK", "text/plain", "OK");
    } else if (is_profile && is_get) {
        struct stat st;
        char msg[64];
        long sz = (stat(OVPN_FILE, &st) == 0) ? (long)st.st_size : 0;
        snprintf(msg, sizeof(msg), "{\"profile_bytes\":%ld}", sz);
        http_send(out, "200 OK", "application/json", msg);
    } else if (is_settings && is_get) {
        gchar *json = http_build_settings_json();
        http_send(out, "200 OK", "application/json", json);
        g_free(json);
    } else if (is_settings && is_post) {
        const char *body = req->str + header_end;
        size_t body_len = req->len - header_end;
        if (body_len > content_length) body_len = content_length;
        GString *failed = g_string_new(NULL);
        int applied = http_apply_settings(body, body_len, failed);
        syslog(LOG_INFO, "settings http: applied %d parameter(s)", applied);
        if (applied) schedule_restart();
        if (failed->len) {
            g_string_prepend(failed, "not saved: ");
            http_send(out, "500 Internal Server Error", "text/plain", failed->str);
        } else {
            http_send(out, "200 OK", "text/plain", "OK");
        }
        g_string_free(failed, TRUE);
    } else {
        http_send(out, "404 Not Found", "text/plain", "Not found");
    }

    g_string_free(req, TRUE);
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    return TRUE;
}

static void http_server_start(void) {
    GError *err = NULL;
    GSocketService *service = g_socket_service_new();
    GInetAddress   *addr    = g_inet_address_new_from_string("127.0.0.1");
    GSocketAddress *saddr   = g_inet_socket_address_new(addr, HTTP_PORT);
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(service), saddr,
                                       G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP,
                                       NULL, NULL, &err)) {
        syslog(LOG_WARNING, "http bind 127.0.0.1:%d failed: %s", HTTP_PORT,
               err ? err->message : "unknown");
        if (err) g_error_free(err);
        g_object_unref(service);
    } else {
        g_signal_connect(service, "incoming", G_CALLBACK(http_on_incoming), NULL);
        g_socket_service_start(service);
        syslog(LOG_INFO, "upload http server on 127.0.0.1:%d", HTTP_PORT);
    }
    g_object_unref(addr);
    g_object_unref(saddr);
}

/* ── main ────────────────────────────────────────────────────────────────── */

static gboolean signal_handler(gpointer loop) {
    syslog(LOG_INFO, "stopping");
    stop_client();
    g_main_loop_quit((GMainLoop *)loop);
    return G_SOURCE_REMOVE;
}

int main(void) {
    GError *error = NULL;

    openlog(APP_NAME, LOG_PID, LOG_USER);
    syslog(LOG_INFO, "starting");

    /* First, before a library installs GLib's signal handler: a stop that arrives
     * while the app starts (AXIS OS restarts it right after an install) waits for
     * the main loop. Added later, it was lost, and AXIS OS killed the app after 90 s. */
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGTERM, signal_handler, loop);
    g_unix_signal_add(SIGINT, signal_handler, loop);

    mkdir(STATE_DIR, 0755);

    AXParameter *handle = ax_parameter_new(APP_NAME, &error);
    if (!handle) {
        syslog(LOG_ERR, "ax_parameter_new: %s", error ? error->message : "unknown");
        if (error) g_error_free(error);
        return 1;
    }
    param_lines_watch(handle);
    g_ax_handle = handle;

    ensure_param(handle, "KeepAliveMinutes", "0", "string");

    load_config_cache(handle);
    write_side_config();
    start_client();

    const char *params[] = {"Username", "Password", "HttpProxyPort", "Socks5Port", "ForwardPorts",
                            "KeepAliveMinutes"};
    for (size_t i = 0; i < sizeof(params) / sizeof(params[0]); i++) {
        if (!param_lines_register(handle, params[i], parameter_changed,
                                            handle, &error)) {
            if (error) { g_error_free(error); error = NULL; }
        }
    }

    http_server_start();

    g_timeout_add_seconds(30, watchdog_cb, NULL);

    syslog(LOG_INFO, "running");
    g_main_loop_run(loop);

    g_main_loop_unref(loop);
    ax_parameter_free(handle);
    return 0;
}
