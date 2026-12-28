// Runs inside the iPhone app while Readwise Reader is open on the X4.
// The Readwise token is entered on this app's page in the iPhone app.
// It is sent only to readwise.io and never to the X4.
var API = "https://readwise.io/api/v3/list/";
var MAX_TEXT = 360;   // bytes of article text per page (keeps each BLE line under 1 KB)
var article = null;   // { id, pages, title, site } for the item being read

x4.onClose(function () {
  article = null;
});

x4.onMessage(function (req) {
  if (!req || typeof req !== "object") return;
  if (req.c === "list") return listItems(String(req.loc || "new"), req.cursor || "");
  if (req.c === "read") return readPage(String(req.id || ""), Number(req.n) || 1);
  if (req.c === "move") return change(String(req.id || ""), "moved");
  if (req.c === "delete") return change(String(req.id || ""), "deleted");
});

function fail(msg) {
  x4.send({ k: "err", msg: msg });
}

var NO_TOKEN = "No Readwise token yet. Add it on the iPhone: Home, Readwise Reader.";

function token() {
  return x4.secret("token") || "";
}

// Plain-text helpers. The X4 font covers ASCII and Latin-1 / Latin Extended-A only.
function fixText(s) {
  return String(s == null ? "" : s)
    .replace(/[\u2018\u2019\u201A\u2032]/g, "'")
    .replace(/[\u201C\u201D\u201E\u2033]/g, "\"")
    .replace(/[\u2013\u2014]/g, "-")
    .replace(/\u2026/g, "...")
    .replace(/[^\x20-\x7E\n\u00A0-\u017F]/g, "");
}

function utf8len(s) {
  var n = 0;
  for (var i = 0; i < s.length; i++) {
    var c = s.charCodeAt(i);
    if (c < 0x80) n += 1;
    else if (c < 0x800) n += 2;
    else if (c >= 0xD800 && c <= 0xDBFF) { n += 4; i++; }
    else n += 3;
  }
  return n;
}

// One line of text, at most max bytes, with "..." when cut.
function cut(s, max) {
  s = fixText(s).replace(/\s+/g, " ").trim();
  if (utf8len(s) <= max) return s;
  while (s.length && utf8len(s + "...") > max) s = s.slice(0, -1);
  return s.replace(/\s+$/, "") + "...";
}

function htmlToText(html) {
  var s = fixText(String(html == null ? "" : html)
      .replace(/&#(x[0-9a-f]+|[0-9]+);/gi, function (all, n) {
        var code = /^x/i.test(n) ? parseInt(n.slice(1), 16) : parseInt(n, 10);
        // "<", ">" and "&" are decoded last, after the tags are gone.
        if (code === 38) return "&amp;";
        if (code === 60) return "&lt;";
        if (code === 62) return "&gt;";
        return code > 0 && code <= 0xFFFF ? String.fromCharCode(code) : " ";
      })
      .replace(/&[lr]squo;/g, "'").replace(/&[lr]dquo;/g, "\"")
      .replace(/&[mn]dash;/g, "-").replace(/&hellip;/g, "..."))
    .replace(/<(script|style)[\s\S]*?<\/\1>/gi, " ")
    .replace(/<br\s*\/?>/gi, "\n")
    .replace(/<\/(p|div|h[1-6]|li|blockquote|tr)>/gi, "\n\n")
    .replace(/<[^>]+>/g, " ")
    .replace(/&nbsp;/g, " ")
    .replace(/&lt;/g, "<")
    .replace(/&gt;/g, ">")
    .replace(/&quot;/g, "\"")
    .replace(/&#39;|&apos;/g, "'")
    .replace(/&amp;/g, "&")
    .replace(/&[#a-zA-Z0-9]+;/g, " ");
  return s.replace(/[ \t]+/g, " ").replace(/ *\n */g, "\n").replace(/\n{3,}/g, "\n\n").trim();
}

// Split text into pages of at most max bytes, breaking on words.
function paginate(text, max) {
  var out = [];
  var cur = "";
  var paras = text.split("\n");
  for (var p = 0; p < paras.length; p++) {
    var words = paras[p].split(/\s+/);
    for (var w = 0; w < words.length; w++) {
      var word = words[w];
      if (!word) continue;
      while (utf8len(word) > max) {
        var k = word.length;
        while (k > 1 && utf8len(word.slice(0, k)) > max) k--;
        if (cur) { out.push(cur); cur = ""; }
        out.push(word.slice(0, k));
        word = word.slice(k);
      }
      var add;
      if (!cur) add = word;
      else if (/\n$/.test(cur)) add = cur + word;
      else add = cur + " " + word;
      if (utf8len(add) > max) {
        out.push(cur);
        cur = word;
      } else {
        cur = add;
      }
    }
    if (cur) {
      if (utf8len(cur) + 1 > max) { out.push(cur); cur = ""; }
      else if (!/\n$/.test(cur)) cur += "\n";
    }
  }
  if (cur) out.push(cur);
  return out
    .map(function (t) { return t.replace(/^\s+|\s+$/g, ""); })
    .filter(function (t) { return t.length > 0; });
}

// Readwise calls

function get(url, t, ok) {
  x4.fetch(url, { method: "GET", headers: { Authorization: "Token " + t } }, function (status, text, error) {
    if (error) return fail("Can't reach Readwise from the iPhone.");
    if (status === 401 || status === 403) return fail("Token rejected (" + status + "). Check it in the iPhone app.");
    if (status === 429) return fail("Readwise rate limit. Wait a minute.");
    if (status !== 200) return fail("Readwise error " + status);
    var body;
    try { body = JSON.parse(text); } catch (e) { return fail("Bad reply from Readwise."); }
    ok(body || {});
  });
}

// Moves a Feed item to the Inbox ("moved") or deletes it from Readwise ("deleted").
function change(id, what) {
  if (!id) return fail("No item selected.");
  var t = token();
  if (!t) return fail(NO_TOKEN);
  var headers = { Authorization: "Token " + t };
  var url = "https://readwise.io/api/v3/delete/" + encodeURIComponent(id) + "/";
  var options = { method: "DELETE", headers: headers };
  if (what === "moved") {
    headers["Content-Type"] = "application/json";
    url = "https://readwise.io/api/v3/update/" + encodeURIComponent(id) + "/";
    options = { method: "PATCH", headers: headers, body: JSON.stringify({ location: "new" }) };
  }
  x4.fetch(url, options, function (status, text, error) {
    if (error) return fail("Can't reach Readwise from the iPhone.");
    if (status === 401 || status === 403) return fail("Token rejected (" + status + "). Check it in the iPhone app.");
    if (status === 429) return fail("Readwise rate limit. Wait a minute.");
    if (status < 200 || status >= 300) return fail("Readwise error " + status);
    if (article && article.id === id) article = null;
    x4.send({ k: what, id: id });
  });
}

function listItems(loc, cursor) {
  if (loc !== "new" && loc !== "feed") return fail("Unknown list.");
  var t = token();
  if (!t) return fail(NO_TOKEN);
  var url = API + "?location=" + loc + "&limit=20" +
    (cursor ? "&pageCursor=" + encodeURIComponent(cursor) : "");
  get(url, t, function (body) {
    var rows = body.results || [];
    for (var i = 0; i < rows.length; i++) {
      var r = rows[i];
      x4.send({
        k: "item",
        loc: loc,
        id: String(r.id),
        t: cut(r.title || "Untitled", 80),
        s: cut(r.site_name || r.author || "", 40),
        r: cut(r.reading_time || "", 14)
      });
    }
    x4.send({ k: "done", loc: loc, next: body.nextPageCursor || "" });
  });
}

function readPage(id, n) {
  if (!id) return fail("No item selected.");
  if (article && article.id === id) return sendPage(n);
  var t = token();
  if (!t) return fail(NO_TOKEN);
  get(API + "?id=" + encodeURIComponent(id) + "&withHtmlContent=true", t, function (body) {
    var r = (body.results || [])[0];
    if (!r) return fail("Item not found in Readwise.");
    var pages = paginate(htmlToText(r.html_content || ""), MAX_TEXT);
    if (!pages.length) pages = ["No text for this item. Open it in the Readwise app."];
    article = {
      id: id,
      pages: pages,
      title: cut(r.title || "Untitled", 80),
      site: cut(r.site_name || r.author || "", 40)
    };
    sendPage(n);
  });
}

function sendPage(n) {
  var total = article.pages.length;
  if (n < 1 || n > total) return fail("No such page.");
  x4.send({
    k: "page",
    id: article.id,
    n: n,
    total: total,
    title: article.title,
    site: article.site,
    text: article.pages[n - 1]
  });
}
