# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# id = "snapmaker-space-browser"
# name = "Snapmaker Space Browser"
# description = "Browse Snapmaker Space models, sign in with the device flow, download into your project."
# author = "wdunn001"
# version = "0.1.0"
# type = "script"
# ///
"""Snapmaker Space browser plugin.

Mirrors the official MakerWorld hub plugin: an HTML window rendered by
orca.host.ui.create_window, all network work done in Python on the Script
worker thread (sandboxed pages have no network). Downloads go through
/model/download/sign, land in the plugin storage folder, and are imported
with tools.call("project_import").

API surface recovered from resources/web/flutter_web/main.dart.js:
  - hosts: api.snapmaker.com (account/oauth/store), api-models.snapmaker.com
    (models), cdn-model.snapmaker.com (images/files), space.snapmaker.com
    (website, external browser only). CN region swaps .com for .cn; v1 is
    oversea-only.
  - anonymous client credential header: Authorization: Basic base64("mall-app:123456")
    (verified live against /model/list; browsing works without it too).
  - OAuth2 device flow (RFC 8628) for user login; downloads require a Bearer
    token (verified: sign returns code 110002 "Missing authorization" without one).
"""

import json
import os
import queue
import re
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

import orca


HOSTS = {
    "api": "https://api.snapmaker.com/api",
    "models": "https://api-models.snapmaker.com/api",
    "cdn": "https://cdn-model.snapmaker.com",
}
CLIENT_ID = "mall-app"
CLIENT_SECRET = "123456"
BASIC_AUTH = "Basic " + __import__("base64").b64encode(
    f"{CLIENT_ID}:{CLIENT_SECRET}".encode()).decode()
DEVICE_SCOPE = "openid profile"
PAGE_SIZE = 24


def _http(method, url, body=None, headers=None, timeout=20):
    """Minimal JSON HTTP client. Raises SnapAPIError on non-2xx."""
    req = urllib.request.Request(url, method=method)
    req.add_header("Authorization", BASIC_AUTH)
    req.add_header("Accept", "application/json")
    req.add_header("User-Agent", "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36")
    if body is not None:
        req.add_header("Content-Type", "application/json")
        body_bytes = json.dumps(body).encode()
    else:
        body_bytes = None
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    try:
        with urllib.request.urlopen(req, body_bytes, timeout=timeout) as resp:
            payload = resp.read()
            ctype = resp.headers.get("Content-Type", "")
    except urllib.error.HTTPError as e:
        payload = e.read()
        ctype = e.headers.get("Content-Type", "")
        raise SnapAPIError(e.code, _safe_json(payload))
    try:
        data = json.loads(payload) if "json" in ctype else None
    except ValueError:
        data = None
    return payload, ctype, data


class SnapAPIError(Exception):
    def __init__(self, code, body):
        super().__init__(f"HTTP {code}: {body}")
        self.code = code
        self.body = body


def _safe_json(payload):
    try:
        return json.loads(payload)
    except Exception:
        return {"raw": payload[:400].decode("utf-8", "replace")}


def _unwrap(data):
    """Snapmaker envelopes every response as {code, msg, data}."""
    if isinstance(data, dict) and "data" in data:
        return data["data"]
    return data


class TokenStore:
    """access/refresh tokens persisted under the plugin storage folder."""

    PATH = os.path.join("", "tokens.json")

    def __init__(self, storage_dir):
        self.dir = storage_dir
        self.path = os.path.join(storage_dir, "tokens.json")
        self._lock = threading.Lock()

    def load(self):
        with self._lock:
            try:
                with open(self.path, encoding="utf-8") as f:
                    tok = json.load(f)
                if isinstance(tok, dict) and tok.get("access_token"):
                    return tok
            except (OSError, ValueError):
                pass
        return None

    def save(self, tok):
        os.makedirs(self.dir, exist_ok=True)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(tok, f)
        os.replace(tmp, self.path)

    def clear(self):
        with self._lock:
            try:
                os.remove(self.path)
            except OSError:
                pass


class SnapClient:
    """All Snapmaker Space API calls. Anonymous browsing needs no token;
    downloads do (device-flow login)."""

    def __init__(self, tokens: TokenStore):
        self.tokens = tokens

    # -- auth ------------------------------------------------------------------

    def device_start(self):
        _, _, data = _http("POST", HOSTS["api"] + "/oauth2/device_authorization",
                           {"grant_type": "urn:ietf:params:oauth:grant-type:device_code",
                            "scope": DEVICE_SCOPE})
        d = _unwrap(data)
        if not d or not d.get("device_code"):
            raise SnapAPIError(0, data)
        return d

    def device_poll(self, device_code):
        _, _, data = _http("POST", HOSTS["api"] + "/oauth2/token",
                           {"grant_type": "urn:ietf:params:oauth:grant-type:device_code",
                            "device_code": device_code})
        d = _unwrap(data)
        return d, data

    def refresh(self, refresh_token):
        _, _, data = _http("POST", HOSTS["api"] + "/oauth2/token",
                           {"grant_type": "refresh_token", "refresh_token": refresh_token})
        d = _unwrap(data)
        if d and d.get("access_token"):
            merged = dict(d)
            merged.setdefault("refresh_token", refresh_token)
            self.tokens.save(merged)
            return merged
        return None

    # -- browsing (anonymous OK) ----------------------------------------------

    def list_models(self, page=1, category=None):
        qs = urllib.parse.urlencode({"page": page, "pageSize": PAGE_SIZE})
        if category:
            qs += "&categoryId=" + str(category)
        _, _, data = _http("GET", HOSTS["models"] + "/model/list?" + qs)
        d = _unwrap(data) or {}
        return d.get("list") or [], d

    def search(self, keyword):
        qs = urllib.parse.urlencode({"keyword": keyword})
        _, _, data = _http("GET", HOSTS["models"] + "/model/suggest?" + qs)
        d = _unwrap(data) or {}
        models = [x for x in (d.get("combined") or []) if x.get("type") == "model"]
        return models

    def detail(self, model_id):
        _, _, data = _http("GET", HOSTS["models"] + f"/model/detail/{model_id}")
        return _unwrap(data)

    # -- downloads (Bearer required) -------------------------------------------

    def download_sign(self, model_id, file_type, profile_id=None):
        tok = self.tokens.load()
        body = {"id": str(model_id), "fileType": file_type}
        if profile_id:
            body["profileId"] = str(profile_id)
        headers = {"Authorization": BASIC_AUTH}
        if tok:
            headers["Authorization"] = "Bearer " + tok["access_token"]
        try:
            _, _, data = _http("POST", HOSTS["models"] + "/model/download/sign", body, headers)
        except SnapAPIError as e:
            if e.code == 401 and tok and tok.get("refresh_token"):
                refreshed = self.refresh(tok["refresh_token"])
                if refreshed:
                    headers["Authorization"] = "Bearer " + refreshed["access_token"]
                    _, _, data = _http("POST", HOSTS["models"] + "/model/download/sign", body, headers)
                else:
                    raise
            else:
                raise
        d = _unwrap(data) or {}
        url = (d.get("url") or d.get("fileUrl") or d.get("downloadUrl")
               or d.get("signedUrl") or d.get("filePath"))
        if not url:
            raise SnapAPIError(0, data)
        return url

    def fetch_bytes(self, url):
        req = urllib.request.Request(url)
        with urllib.request.urlopen(req, timeout=120) as resp:
            ctype = resp.headers.get("Content-Type", "")
            return resp.read(), ctype


# -- page ----------------------------------------------------------------------

PAGE = r'''<!doctype html><html><head><meta charset="utf-8"><style>
:root{color-scheme:light dark;--a:#e8590c;--line:rgba(127,127,127,.25);--soft:rgba(127,127,127,.08)}
*{box-sizing:border-box}body{margin:0;font:13px/1.45 var(--orca-font,system-ui,sans-serif);display:flex;flex-direction:column;height:100vh;color:var(--orca-fg,#20242a);background:var(--orca-bg,#fafafa)}
header{padding:10px 16px;border-bottom:1px solid var(--line);display:flex;align-items:center;gap:12px}h1{font-size:16px;margin:0}.brand{color:var(--a);font-weight:700}
.spacer{flex:1}.badge{padding:2px 8px;border:1px solid var(--line);border-radius:20px;font-size:11px;opacity:.75}
button{font:inherit;cursor:pointer;border-radius:7px;border:1px solid var(--line);background:transparent;padding:6px 12px}
button.primary{background:var(--a);border-color:var(--a);color:#fff}button:disabled{opacity:.45;cursor:default}
input{font:inherit;background:var(--orca-bg,#fafafa);color:inherit;border:1px solid var(--line);border-radius:7px;padding:6px 9px}
.bar{padding:8px 16px;display:flex;gap:10px;align-items:center;border-bottom:1px solid var(--line)}
#search{flex:1;max-width:340px}
.grid{flex:1;overflow:auto;padding:14px;display:grid;grid-template-columns:repeat(auto-fill,minmax(210px,1fr));gap:14px;align-content:start}
.card{border:1px solid var(--line);border-radius:10px;overflow:hidden;display:flex;flex-direction:column;background:var(--soft)}
.cover{width:100%;aspect-ratio:1/1;object-fit:cover;background:rgba(127,127,127,.12);display:block}
.meta{padding:9px 11px;display:flex;flex-direction:column;gap:5px;flex:1}
.title{font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.creator{opacity:.65;font-size:11px}.stats{display:flex;gap:10px;font-size:11px;opacity:.7}
.nsfw{position:absolute;top:8px;left:8px;background:#c33;color:#fff;border-radius:4px;padding:1px 6px;font-size:10px}
.cardwrap{position:relative}
.dl{margin-top:auto}
.empty{padding:40px;text-align:center;opacity:.6;grid-column:1/-1}
.modal-backdrop{position:fixed;inset:0;background:rgba(0,0,0,.45);display:none;align-items:center;justify-content:center;z-index:10}
.modal-backdrop.show{display:flex}
.modal{background:var(--orca-bg,#fafafa);border:1px solid var(--line);border-radius:12px;width:min(680px,92vw);max-height:86vh;display:flex;flex-direction:column;overflow:hidden}
.modal header{border-bottom:1px solid var(--line)}
.modal .body{padding:16px;overflow:auto;flex:1}
.login-code{font-family:ui-monospace,monospace;font-size:34px;letter-spacing:4px;text-align:center;padding:18px;background:var(--soft);border-radius:10px;margin:10px 0}
.login-link{text-align:center;word-break:break-all;font-size:12px;opacity:.8}
.status{padding:7px 16px;border-top:1px solid var(--line);opacity:.75;font-size:12px}
.status.err{color:#c33}
.profiles{display:flex;flex-wrap:wrap;gap:6px;margin:10px 0}
.pill{border:1px solid var(--line);border-radius:20px;padding:3px 10px;font-size:11px;cursor:pointer}
.pill:hover{border-color:var(--a)}
.desc img{max-width:100%}
</style></head><body>
<header><span class="brand">◈</span><h1>Snapmaker Space</h1>
<span class="badge" id="who">anonymous</span><button id="logout" hidden>Log out</button>
<button class="primary" id="loginbtn">Log in</button></header>
<div class="bar"><input id="search" placeholder="Search models…"><span class="badge" id="pageinfo"></span>
<button id="prev" disabled>‹ Prev</button><button id="next" disabled>Next ›</button>
<button id="refresh">Refresh</button></div>
<div class="grid" id="grid"><div class="empty">Loading…</div></div>
<footer class="status" id="status">Ready.</footer>

<div class="modal-backdrop" id="loginback"><div class="modal">
<header><h1>Sign in to Snapmaker Space</h1><span class="spacer"></span><button id="logincancel">Cancel</button></header>
<div class="body"><p>Open this link on any device and enter the code:</p>
<div class="login-code" id="usercode">····-····</div>
<p class="login-link" id="veruri"></p>
<p style="text-align:center;opacity:.7" id="loginstate">Waiting for approval…</p></div></div></div>

<div class="modal-backdrop" id="detailback"><div class="modal">
<header><h1 id="dtitle">Model</h1><span class="spacer"></span><button id="detailclose">Close</button></header>
<div class="body" id="dbody"></div></div></div>

<script>
const $=id=>document.getElementById(id);
let S={auth:null,models:[],page:1,totalPages:1,q:'',detail:null,busy:false,req:0,replies:{}};
function send(cmd,extra={}){S.req++;const id=S.req;orca.postMessage({command:cmd,req:id,...extra});return id}
function esc(x){return String(x??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]))}
function setStatus(t,err){$('status').textContent=t;$('status').className='status'+(err?' err':'')}
function paintAuth(){const a=S.auth;$('who').textContent=a&&a.logged_in?(a.username||'signed in'):'anonymous';
 $('loginbtn').hidden=!!(a&&a.logged_in);$('logout').hidden=!(a&&a.logged_in)}
function paintGrid(){const g=$('grid');if(!S.models.length){g.innerHTML='<div class="empty">'+(S.q?'No matches.':'Nothing here.')+'</div>';return}
 g.innerHTML=S.models.map(m=>`<div class="cardwrap"><span class="nsfw" ${m.is_nsfw?'':'style="display:none"'}>NSFW</span>
 <div class="card" data-id="${esc(m.id)}"><img class="cover" loading="lazy" src="${esc(m.cover_url||'')}" onerror="this.style.visibility='hidden'">
 <div class="meta"><div class="title">${esc(m.translatedTitle||m.title)}</div><div class="creator">${esc(m.creator_name||'')}</div>
 <div class="stats"><span>♥ ${m.like_count??0}</span><span>⬇ ${m.download_count??0}</span>${m.is_official_pick?'<span style="color:var(--a)">★ pick</span>':''}</div>
 <button class="dl primary" data-dl="${esc(m.id)}">Download</button></div></div></div>`).join('')}
function paintPager(){$('pageinfo').textContent=`Page ${S.page}`;$('prev').disabled=S.page<=1;$('next').disabled=S.page>=S.totalPages}
orca.onMessage(m=>{
 if(m.command==='state'){S.auth=m.auth;paintAuth();if(m.models){S.models=m.models;S.page=m.page||1;S.totalPages=m.total_pages||1;paintGrid();paintPager()}setStatus(m.error||m.message||'Ready.',!!m.error);return}
 if(m.command==='login'){S.login=m;showLogin(m);return}
 if(m.command==='login_state'){$('loginstate').textContent=m.text||'';if(m.done){hideLogin();if(m.ok)load(1)}else setStatus(m.text||'',true);return}
 if(m.command==='list'){S.models=m.list||[];S.page=m.page||1;S.totalPages=Math.max(1,Math.ceil((m.total||0)/24));paintGrid();paintPager();setStatus('',false);return}
 if(m.command==='search'){S.models=m.models||[];S.page=1;S.totalPages=1;paintGrid();paintPager();setStatus('',false);return}
 if(m.command==='detail'){showDetail(m);return}
 if(m.command==='imported'){setStatus(`Imported ${esc(m.title||'model')} → your project.`,false);hideDetail();return}
 if(m.command==='error'){setStatus(m.msg||String(m),true);if(m.login_failed)hideLogin();return}
});
function showLogin(m){$('usercode').textContent=m.user_code;$('veruri').innerHTML=`<a href="${esc(m.verification_uri_complete)}" target="_blank">${esc(m.verification_uri_complete)}</a>`;$('loginstate').textContent='Waiting for approval…';$('loginback').classList.add('show')}
function hideLogin(){$('loginback').classList.remove('show')}
$('logincancel').onclick=()=>{send('login_cancel');hideLogin()};
$('loginbtn').onclick=()=>send('login_start');
$('logout').onclick=()=>{send('logout');S.auth=null;paintAuth();load(1)};
$('refresh').onclick=()=>load(S.q?undefined:S.page);
$('prev').onclick=()=>load(S.page-1);$('next').onclick=()=>load(S.page+1);
let deb; $('search').oninput=e=>{clearTimeout(deb);const q=e.target.value.trim();deb=setTimeout(()=>{if(q)send('search',{q});else load(1)},400)};
$('grid').onclick=e=>{const dl=e.target.closest('[data-dl]');if(dl){startDownload(dl.dataset.dl);return}
 const c=e.target.closest('.card');if(c)send('detail',{id:c.dataset.id})};
function startDownload(id){if(!(S.auth&&S.auth.logged_in)){send('login_start');return}send('download',{id,file_type:'stl'})}
function showDetail(m){S.detail=m;$('dtitle').textContent=m.translatedTitle||m.title||'Model';
 const profs=(m.profiles||[]).map(p=>`<span class="pill" data-prof="${esc(p.id||'')}">${esc(p.name||p.printer_model||'profile')}</span>`).join('');
 $('dbody').innerHTML=`<div class="desc">${m.description_html?sanitize(m.description_html):'<p>No description.</p>'}</div>
 ${profs?`<div class="muted">Print profiles</div><div class="profiles">${profs}</div>`:''}
 <button class="primary" id="dlmain">Download STL</button>`;
 $('detailback').classList.add('show');
 $('dlmain').onclick=()=>{const sel=document.querySelector('.pill.sel');startDownload(m.id,sel?sel.dataset.prof:null)};
 $('dbody').querySelectorAll('.pill').forEach(p=>p.onclick=()=>{$('dbody').querySelectorAll('.pill').forEach(x=>x.classList.remove('sel'));p.classList.add('sel')})}
function sanitize(h){const t=document.createElement('template');t.innerHTML=h;
 t.content.querySelectorAll('script,iframe,object,embed').forEach(n=>n.remove());return t.innerHTML}
$('detailclose').onclick=()=>hideDetail();
function hideDetail(){$('detailback').classList.remove('show')}
function load(page){if(page===undefined)page=S.page;setStatus('Loading…',false);send('list',{page})}
paintAuth();load(1);
</script></body></html>'''


class SnapmakerSpaceBrowser(orca.script.ScriptPluginCapabilityBase):
    window = None
    _commands = None
    _cancelled = False

    def get_name(self):
        return "Snapmaker Space Browser"

    # -- worker loop -----------------------------------------------------------

    def execute(self):
        if self.window is not None and self.window.is_open():
            return orca.ExecutionResult.success("Snapmaker Space is already open.")
        commands = queue.Queue()
        self._commands = commands
        try:
            if self._cancelled:
                return orca.ExecutionResult.success("Snapmaker Space closed.")
            self.window = orca.host.ui.create_window(
                title="Snapmaker Space", html=PAGE, width=1200, height=800,
                on_message=self._on_message,
                on_close=self._on_close,
            )
            client = SnapClient(TokenStore(orca.host.plugin.storage()))
            while True:
                message = commands.get()
                if self._cancelled or message.get("command") == "close":
                    return orca.ExecutionResult.success("Snapmaker Space closed.")
                try:
                    reply = self._handle(client, message)
                except Exception as error:  # noqa: BLE001 - surface to the page
                    reply = {"command": "error", "msg": str(error)}
                window = self.window
                if window is not None and window.is_open():
                    window.post(reply)
        except Exception as error:  # noqa: BLE001
            return orca.ExecutionResult.failure(
                orca.PluginResult.RecoverableError, "Snapmaker Space failed: %s" % error)
        finally:
            if self._commands is commands:
                self._commands = None
            self.window = None

    def _on_message(self, message):
        message = dict(message) if isinstance(message, dict) else {}
        cmd = message.get("command")
        if cmd in ("login_start", "download"):
            self._enqueue(message)
            return
        # Fast paths answered on the UI thread where cheap.
        try:
            client = SnapClient(TokenStore(orca.host.plugin.storage()))
            if cmd == "state":
                tok = client.tokens.load()
                reply = {"command": "state", "auth": {
                    "logged_in": bool(tok),
                    "username": (tok or {}).get("username", "")}}
            elif cmd == "list":
                models, meta = client.list_models(int(message.get("page", 1)))
                reply = {"command": "list", "list": models,
                         "page": int(message.get("page", 1)),
                         "total": meta.get("total", len(models))}
            elif cmd == "search":
                reply = {"command": "search", "models": client.search(str(message.get("q", "")))}
            elif cmd == "detail":
                reply = {"command": "detail", **(client.detail(str(message.get("id", ""))) or {})}
            elif cmd == "logout":
                client.tokens.clear()
                reply = {"command": "state", "auth": {"logged_in": False, "username": ""}}
            else:
                reply = {"command": "error", "msg": "Unknown command: %s" % cmd}
        except Exception as error:  # noqa: BLE001
            reply = {"command": "error", "msg": str(error)}
        window = self.window
        if window is not None and window.is_open():
            window.post(reply)

    def _on_close(self):
        self._enqueue({"command": "close"})

    def on_cancelled(self):
        self._cancelled = True
        self._enqueue({"command": "close"})

    def _enqueue(self, message):
        commands = self._commands
        if commands is not None:
            commands.put(message)

    # -- heavy commands (worker thread) ----------------------------------------

    def _handle(self, client, message):
        cmd = message.get("command")
        if cmd == "login_start":
            return self._login_flow(client)
        if cmd == "download":
            return self._download(client, message)
        return {"command": "error", "msg": "Unknown worker command: %s" % cmd}

    def _login_flow(self, client):
        dev = client.device_start()
        interval = max(2, int(dev.get("interval", 5)))
        expires_in = int(dev.get("expires_in", 300))
        deadline = time.monotonic() + expires_in
        device_code = dev["device_code"]
        while time.monotonic() < deadline and not self._cancelled:
            d, raw = client.device_poll(device_code)
            if d and d.get("access_token"):
                d["username"] = ""
                client.tokens.save(d)
                return {"command": "login_state", "done": True, "ok": True,
                        "text": "Signed in."}
            code = (raw or {}).get("code") if isinstance(raw, dict) else None
            if code == 110005:  # authorization_pending
                pass
            elif code in (110006, 110007, 110008):  # expired / denied / slow_down-ish
                return {"command": "error", "msg": "Sign-in failed (code %s). Try again." % code,
                        "login_failed": True}
            time.sleep(interval)
        return {"command": "error", "msg": "Sign-in timed out.", "login_failed": True}

    def _download(self, client, message):
        model_id = str(message.get("id", ""))
        file_type = str(message.get("file_type", "stl"))
        profile_id = message.get("profile_id")
        detail = client.detail(model_id) or {}
        title = re.sub(r"[^\w.-]+", "_", (detail.get("translatedTitle")
                                           or detail.get("title") or "model"))[:80]
        url = client.download_sign(model_id, file_type, profile_id)
        payload, ctype = client.fetch_bytes(url)
        ext = os.path.splitext(urllib.parse.urlparse(url).path)[1] or ".stl"
        name = f"{title}{ext}"
        storage = orca.host.plugin.storage()
        os.makedirs(storage, exist_ok=True)
        path = os.path.join(storage, name)
        with open(path, "wb") as f:
            f.write(payload)
        result = orca.host.tools.call("project_import", {"paths": [path]})
        ok = isinstance(result, dict) and result.get("code", 0) in (0, None)
        return {"command": "imported", "title": title, "ok": bool(ok),
                "msg": "" if ok else str(result)}


@orca.plugin
class SnapmakerSpacePackage(orca.base):
    def register_capabilities(self):
        orca.request_permissions(
            network_http=[
                "https://api.snapmaker.com",
                "https://api-models.snapmaker.com",
                "https://cdn-model.snapmaker.com",
                "https://space.snapmaker.com",
            ],
            tools=True,
        )
        orca.register_capability(SnapmakerSpaceBrowser)
