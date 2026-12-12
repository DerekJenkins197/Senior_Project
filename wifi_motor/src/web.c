#include "FreeRTOS.h"
#include "task.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/netif.h"
#include "lwip/tcp.h"

#include "dhcpserver.h"
#include "rfid.h"
#include "stepper.h"
#include "web.h"

/* Minimal HTTP/1.1 server on the lwIP raw API. Every callback here runs in the
 * lwIP tcpip thread, one at a time, so the connection pool needs no locking.
 * The only things they touch outside this file are the stepper_* calls, which
 * are safe from any task.
 */

#define HTTP_PORT       80
#define MAX_CONNS       4
#define REQ_BUF_SIZE    512
#define RESP_BUF_SIZE   4096
#define POLL_INTERVAL   10  // in units of 500 ms
#define IDLE_POLL_LIMIT 2   // close connections idle for this many poll intervals
#define STATUS_PRINT_MS 10000

typedef struct {
    bool in_use;
    struct tcp_pcb *pcb;
    char req[REQ_BUF_SIZE];
    size_t req_len;
    char resp[RESP_BUF_SIZE];
    size_t resp_len;
    size_t resp_queued;
    size_t resp_acked;
    int idle_polls;
} http_conn_t;

static http_conn_t conns[MAX_CONNS];

static const char INDEX_HTML[] =
    "<!doctype html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Smart Trigger</title><style>"
    "body{font-family:system-ui,sans-serif;background:#10141a;color:#e6e9ef;margin:0;"
    "display:flex;justify-content:center;padding:32px 16px}"
    ".card{background:#1b212b;border-radius:12px;padding:24px;max-width:360px;width:100%}"
    "h1{font-size:1.4rem;margin:0 0 4px}p.sub{color:#8b95a7;margin:0 0 20px}"
    "#state{font-size:2rem;font-weight:700;text-align:center;padding:24px 0;"
    "border-radius:8px;background:#10141a;margin-bottom:8px}"
    ".locked{color:#f87171}.unlocked{color:#4ade80}.moving{color:#facc15}"
    ".row{display:flex;justify-content:space-between;padding:10px 0;border-top:1px solid #2a3240}"
    ".v{font-weight:600}.mono{font-family:ui-monospace,monospace;letter-spacing:.05em}"
    ".ok{color:#4ade80}.bad{color:#f87171}"
    "button{margin-top:20px;width:100%;padding:18px;font-size:1.2rem;font-weight:600;"
    "border:0;border-radius:8px;background:#3b82f6;color:#fff;cursor:pointer}"
    "button:active{background:#2563eb}"
    "</style></head><body><div class=\"card\">"
    "<h1>Smart Trigger</h1><p class=\"sub\" id=\"sub\">connecting&hellip;</p>"
    "<div id=\"state\">-</div>"
    "<div class=\"row\"><span>Shaft angle</span><span class=\"v\" id=\"deg\">-</span></div>"
    "<div class=\"row\"><span>Last tag UID</span><span class=\"v mono\" id=\"uid\">-</span></div>"
    "<div class=\"row\"><span>Tag result</span><span class=\"v\" id=\"auth\">-</span></div>"
    "<div class=\"row\"><span>Last read</span><span class=\"v\" id=\"age\">-</span></div>"
    "<button id=\"btn\">-</button></div><script>"
    "var t;function $(i){return document.getElementById(i)}"
    "function show(s){var st=$('state');"
    "if(s.locked){st.textContent='Locked';st.className='locked'}"
    "else if(s.unlocked){st.textContent='Unlocked';st.className='unlocked'}"
    "else if(s.moving){st.textContent=s.target_unlocked?'Unlocking\\u2026':'Locking\\u2026';st.className='moving'}"
    "else{st.textContent='Stopped between';st.className='moving'}"
    "$('deg').textContent=s.degrees+'\\u00b0';"
    "var r=s.rfid,a=$('auth');"
    "if(!r.reads){$('uid').textContent='none yet';a.textContent='-';a.className='v';$('age').textContent='-'}"
    "else{$('uid').textContent=r.uid;"
    "a.textContent=r.present?'Authorized (on reader)':r.authorized?'Authorized':r.checksum_ok?'Not authorized':'Bad checksum';"
    "a.className='v '+(r.authorized?'ok':'bad');"
    "$('age').textContent=r.age_ms<1000?'just now':Math.round(r.age_ms/1000)+' s ago'}"
    "$('btn').textContent=s.target_unlocked?'Lock':'Unlock';"
    "$('sub').textContent='Connected';"
    "clearTimeout(t);t=setTimeout(()=>req('/api/status'),s.moving?300:1000)}"
    "function req(u){fetch(u).then(r=>r.json()).then(show)"
    ".catch(()=>{$('sub').textContent='Connection lost';clearTimeout(t);"
    "t=setTimeout(()=>req('/api/status'),2000)})}"
    "$('btn').onclick=()=>req('/api/toggle');"
    "req('/api/status');"
    "</script></body></html>";

_Static_assert(sizeof(INDEX_HTML) < RESP_BUF_SIZE - 256, "index page too large for response buffer");

static int format_status(char *buf, size_t size)
{
    stepper_status_t s;
    stepper_get_status(&s);
    rfid_status_t r;
    rfid_get_status(&r);
    // A frame with a bad checksum can hold any bytes; keep the JSON string to hex digits
    for (char *p = r.uid; *p; p++) {
        if (!isxdigit((unsigned char)*p)) {
            *p = '?';
        }
    }
    return snprintf(buf, size,
                    "{\"locked\":%s,\"unlocked\":%s,\"moving\":%s,\"target_unlocked\":%s,"
                    "\"position\":%ld,\"degrees\":%ld,"
                    "\"rfid\":{\"uid\":\"%s\",\"checksum_ok\":%s,\"authorized\":%s,\"present\":%s,"
                    "\"reads\":%lu,\"age_ms\":%lu}}",
                    s.locked ? "true" : "false",
                    s.unlocked ? "true" : "false",
                    s.moving ? "true" : "false",
                    s.target_unlocked ? "true" : "false",
                    (long)s.position,
                    (long)(s.position * 360 / PULSES_PER_REV),
                    r.uid,
                    r.checksum_ok ? "true" : "false",
                    r.authorized ? "true" : "false",
                    r.valid_present ? "true" : "false",
                    (unsigned long)r.reads,
                    (unsigned long)r.age_ms);
}

static void set_response(http_conn_t *c, int status, const char *reason,
                         const char *content_type, const char *body, size_t body_len)
{
    int hdr_len = snprintf(c->resp, RESP_BUF_SIZE,
                           "HTTP/1.1 %d %s\r\n"
                           "Content-Type: %s\r\n"
                           "Content-Length: %u\r\n"
                           "Cache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n",
                           status, reason, content_type, (unsigned)body_len);
    if (hdr_len + body_len > RESP_BUF_SIZE) {
        body_len = RESP_BUF_SIZE - hdr_len;
    }
    memcpy(c->resp + hdr_len, body, body_len);
    c->resp_len = hdr_len + body_len;
}

static void handle_request(http_conn_t *c)
{
    char method[8] = "";
    char path[128] = "";
    sscanf(c->req, "%7s %127s", method, path);

    char *query = strchr(path, '?');
    if (query) {
        *query = '\0';
    }

    if (strcmp(method, "GET") != 0) {
        static const char msg[] = "Method not allowed\n";
        set_response(c, 405, "Method Not Allowed", "text/plain", msg, sizeof(msg) - 1);
        return;
    }

    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        set_response(c, 200, "OK", "text/html; charset=utf-8", INDEX_HTML, sizeof(INDEX_HTML) - 1);
        return;
    }

    bool is_api = true;
    if (strcmp(path, "/api/toggle") == 0) {
        printf("web: toggle\n");
        stepper_toggle_lock();
    } else if (strcmp(path, "/api/lock") == 0) {
        printf("web: lock\n");
        stepper_lock();
    } else if (strcmp(path, "/api/unlock") == 0) {
        printf("web: unlock\n");
        stepper_unlock();
    } else if (strcmp(path, "/api/status") != 0) {
        is_api = false;
    }

    if (is_api) {
        char json[384];
        int len = format_status(json, sizeof(json));
        set_response(c, 200, "OK", "application/json", json, len);
    } else {
        static const char msg[] = "Not found\n";
        set_response(c, 404, "Not Found", "text/plain", msg, sizeof(msg) - 1);
    }
}

static err_t http_close(http_conn_t *c)
{
    err_t err = ERR_OK;
    struct tcp_pcb *pcb = c->pcb;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    if (tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
        err = ERR_ABRT;
    }
    c->in_use = false;
    return err;
}

// Queue as much of the response as the send buffer allows; the rest goes out from http_sent
static err_t http_send_more(http_conn_t *c)
{
    while (c->resp_queued < c->resp_len) {
        size_t chunk = c->resp_len - c->resp_queued;
        u16_t space = tcp_sndbuf(c->pcb);
        if (space == 0) {
            break;
        }
        if (chunk > space) {
            chunk = space;
        }
        err_t err = tcp_write(c->pcb, c->resp + c->resp_queued, chunk, TCP_WRITE_FLAG_COPY);
        if (err == ERR_MEM) {
            break;
        }
        if (err != ERR_OK) {
            return err;
        }
        c->resp_queued += chunk;
    }
    return tcp_output(c->pcb);
}

static err_t http_sent(void *arg, struct tcp_pcb *pcb, u16_t len)
{
    (void)pcb;
    http_conn_t *c = arg;
    c->idle_polls = 0;
    c->resp_acked += len;
    if (c->resp_acked >= c->resp_len) {
        return http_close(c);
    }
    if (http_send_more(c) != ERR_OK) {
        return http_close(c);
    }
    return ERR_OK;
}

static err_t http_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    http_conn_t *c = arg;
    if (!p) {
        return http_close(c);               // client closed its side
    }
    if (err != ERR_OK) {
        pbuf_free(p);
        return http_close(c);
    }

    c->idle_polls = 0;
    if (c->resp_len == 0) {
        size_t room = REQ_BUF_SIZE - 1 - c->req_len;
        size_t n = p->tot_len < room ? p->tot_len : room;
        pbuf_copy_partial(p, c->req + c->req_len, n, 0);
        c->req_len += n;
        c->req[c->req_len] = '\0';
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);

    // Only the request line matters, so respond once headers end or the buffer fills
    if (c->resp_len == 0 && (strstr(c->req, "\r\n\r\n") || c->req_len >= REQ_BUF_SIZE - 1)) {
        handle_request(c);
        if (http_send_more(c) != ERR_OK) {
            return http_close(c);
        }
    }
    return ERR_OK;
}

static err_t http_poll(void *arg, struct tcp_pcb *pcb)
{
    (void)pcb;
    http_conn_t *c = arg;
    if (++c->idle_polls >= IDLE_POLL_LIMIT) {
        return http_close(c);
    }
    return ERR_OK;
}

static void http_err(void *arg, err_t err)
{
    (void)err;
    http_conn_t *c = arg;
    if (c) {
        c->in_use = false;                  // lwIP has already freed the pcb
    }
}

static err_t http_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !pcb) {
        return ERR_VAL;
    }
    http_conn_t *c = NULL;
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!conns[i].in_use) {
            c = &conns[i];
            break;
        }
    }
    if (!c) {
        tcp_abort(pcb);                     // all slots busy; the browser will retry
        return ERR_ABRT;
    }
    memset(c, 0, sizeof(*c));
    c->in_use = true;
    c->pcb = pcb;
    tcp_arg(pcb, c);
    tcp_recv(pcb, http_recv);
    tcp_sent(pcb, http_sent);
    tcp_err(pcb, http_err);
    tcp_poll(pcb, http_poll, POLL_INTERVAL);
    return ERR_OK;
}

static bool http_server_start(void)
{
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb) {
        return false;
    }
    if (tcp_bind(pcb, IP_ANY_TYPE, HTTP_PORT) != ERR_OK) {
        tcp_close(pcb);
        return false;
    }
    struct tcp_pcb *listen_pcb = tcp_listen_with_backlog(pcb, MAX_CONNS);
    if (!listen_pcb) {
        tcp_close(pcb);
        return false;
    }
    tcp_accept(listen_pcb, http_accept);
    return true;
}

void web_task(void *params)
{
    (void)params;

    // With lwIP on FreeRTOS, the CYW43 has to be started from a task
    if (cyw43_arch_init() != 0) {
        printf("web: Wi-Fi chip init failed\n");
        vTaskDelete(NULL);
    }
    stepper_led_ready();

    cyw43_arch_enable_ap_mode(AP_SSID, AP_PASSWORD, CYW43_AUTH_WPA2_AES_PSK);
    struct netif *netif = &cyw43_state.netif[CYW43_ITF_AP];

    cyw43_arch_lwip_begin();
    bool dhcp_ok = dhcp_server_start(netif_ip4_addr(netif), netif_ip4_netmask(netif));
    bool http_ok = http_server_start();
    cyw43_arch_lwip_end();

    if (!dhcp_ok) {
        printf("web: DHCP server failed to start\n");
    }
    if (!http_ok) {
        printf("web: HTTP server failed to start\n");
        vTaskDelete(NULL);
    }
    printf("web: access point \"%s\" up (password \"%s\")\n", AP_SSID, AP_PASSWORD);

    // Everything else happens in lwIP callbacks; just keep reminding where to connect
    while (1) {
        printf("web: join \"%s\" and open http://%s/\n", AP_SSID, ip4addr_ntoa(netif_ip4_addr(netif)));
        vTaskDelay(pdMS_TO_TICKS(STATUS_PRINT_MS));
    }
}
