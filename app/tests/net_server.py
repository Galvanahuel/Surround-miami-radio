#!/usr/bin/env python3
"""Internet de mentira para tests/net_test.cpp y tests/ui_test.c.

Atiende solo en 127.0.0.1 y ::1 (y en <puerto>+100 solo en 127.0.0.1): archivos con rangos, descargas que se cortan, radios
con titulos ICY, HLS en vivo, el catalogo de radios y las respuestas de
YouTube (con enlaces que vencen). Las pruebas no salen a internet.

  net_server.py <puerto> <carpeta de make_online.sh>
"""
import json
import os
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

PORT, ROOT = int(sys.argv[1]), sys.argv[2]
BASE = f"http://127.0.0.1:{PORT}"
START = time.time()
MIB = 1024 * 1024
TYPES = {".mp3": "audio/mpeg", ".aac": "audio/aac", ".m4a": "audio/mp4", ".webm": "audio/webm", ".flac": "audio/flac",
         ".m3u8": "application/vnd.apple.mpegurl", ".ts": "video/mp2t", ".opus": "audio/ogg", ".ogg": "audio/ogg"}
lock = threading.Lock()
uses = {}          # pedidos por enlace o por direccion
links = 0


def count(key):
    with lock:
        uses[key] = uses.get(key, 0) + 1
        return uses[key]


def load(name):
    with open(os.path.join(ROOT, name), "rb") as f:
        return f.read()


def link(name, client, limit):
    """Un enlace como los de googlevideo: rechaza despues de 'limit' pedidos."""
    global links
    with lock:
        links += 1
        return f"{BASE}/videoplayback/{name}?n={links}&c={client}&limite={limit}"


def fmt(itag, name, client, limit=100, **more):
    size = os.path.getsize(os.path.join(ROOT, name))
    mime = 'audio/webm; codecs="opus"' if name.endswith("webm") else 'audio/mp4; codecs="mp4a.40.2"'
    return {"itag": itag, "url": link(name, client, limit), "mimeType": mime, "bitrate": 128000,
            "contentLength": str(size), "audioSampleRate": "48000", **more}


def player(video, client, visitor, six):
    bot = {"responseContext": {}, "playabilityStatus": {"status": "LOGIN_REQUIRED",
                                                        "reason": "Sign in to confirm you’re not a bot"}}
    if not visitor.startswith("sesion"):            # como YouTube en una red que vigila
        return bot
    if video in ("solo_ipv6__", "solo_ipv4__") and six != (video == "solo_ipv6__"):
        return bot                                  # el freno es por direccion
    if video == "gastada____":                      # la primera sesion que lo pide ya no sirve
        with lock:
            if uses.setdefault("gastada", visitor) == visitor:
                return bot

    def answer(formats, title="Video de prueba", **streaming):
        return {"responseContext": {"visitorData": "prueba"}, "playabilityStatus": {"status": "OK"},
                "videoDetails": {"videoId": video, "title": title, "author": "Canal", "lengthSeconds": "3"},
                "streamingData": {"adaptiveFormats": formats, **streaming}}

    video_only = {"itag": 137, "url": BASE + "/no", "mimeType": 'video/mp4; codecs="avc1.640028"', "bitrate": 1,
                  "contentLength": "5", "height": 1080}
    if video in ("corto______", "corto2_____", "gastada____", "solo_ipv6__", "solo_ipv4__"):
        return answer([video_only, fmt(251, "corto.webm", client)], "Tema " + video.strip("_"))
    if video == "largo______":                      # cada enlace sirve para dos pedazos
        return answer([fmt(251, "largo.webm", client, 2)])
    if video == "envolvente_":                      # y aca para uno
        return answer([fmt(251, "corto.webm", client), fmt(258, "envolvente.m4a", client, 1)])
    if video == "roto51_____":                      # el 5.1 no se puede decodificar
        return answer([fmt(258, "hls/ts.m3u8", client), fmt(251, "corto.webm", client)])
    if video == "doblado____":
        return answer([fmt(251, "doblado.webm", client, audioTrack={"id": "en-US.3", "audioIsDefault": True}),
                       fmt(251, "corto.webm", client, audioTrack={"id": "es-419.4", "audioIsDefault": False}),
                       fmt(251, "doblado.webm", client, isDrc=True, audioTrack={"id": "es-419.4"})])
    if video == "rechazado__":                      # los enlaces del primer cliente no andan
        return answer([fmt(251, "corto.webm", client, 0 if client == "VISIONOS" else 100)])
    if video == "bloqueado__":                      # el primer cliente con dos sesiones y otro; y dos mas por el otro camino
        if count("bloqueado") > 5:
            bot["playabilityStatus"]["reason"] = "insistio de mas"
        return bot
    if video == "en_vivo____":
        return answer([], hlsManifestUrl=BASE + "/vivo/maestra.m3u8")
    if video == "cifrado____":
        return answer([{"itag": 251, "signatureCipher": "s=abc&sp=sig&url=http%3A%2F%2F127.0.0.1%2Fx",
                        "mimeType": 'audio/webm; codecs="opus"', "contentLength": "5"}])
    return {"playabilityStatus": {"status": "ERROR", "reason": "Video unavailable"}}


def video_row(video, title, length="0:03"):
    return {"videoRenderer": {"videoId": video, "title": {"runs": [{"text": title}]},
                              "ownerText": {"runs": [{"text": "Canal Ñandú"}]}, "lengthText": {"simpleText": length}}}


def lockup_row(i):
    """Una fila como las que manda YouTube en las listas desde fines de 2026."""
    menu = [{"title": {"content": "Opción"}, "relleno": "x" * 100} for _ in range(90)]      # pesa como la de verdad
    badge = {"thumbnailBadgeViewModel": {"text": "3:40", "badgeStyle": "THUMBNAIL_OVERLAY_BADGE_STYLE_DEFAULT"}}
    parts = [[{"text": {"content": "Canal Ñandú"}}], [{"text": {"content": "1.1M views"}}, {"text": {"content": "6 years ago"}}]]
    return {"lockupViewModel": {
        "contentId": f"lista{i:06d}", "contentType": "LOCKUP_CONTENT_TYPE_VIDEO",
        "contentImage": {"thumbnailViewModel": {"overlays": [{"thumbnailBottomOverlayViewModel": {"badges": [badge]}}]}},
        "metadata": {"lockupMetadataViewModel": {
            "title": {"content": f"Tema {i}"},
            "metadata": {"contentMetadataViewModel": {"metadataRows": [{"metadataParts": p} for p in parts]}}}},
        "menu": menu}}


def playlist_page(first, last, token=None):
    """Una pagina de una lista: la marca de la que sigue va al lado de los temas, y otra, al final, trae listas sugeridas."""
    def more(name):
        return {"continuationItemViewModel": {"continuationCommand": {
            "innertubeCommand": {"continuationCommand": {"token": name, "request": "CONTINUATION_REQUEST_TYPE_BROWSE"}}}}}
    rows = [lockup_row(i) for i in range(first, last)] + ([more(token)] if token else [])
    return {"contents": {"sectionListRenderer": {"contents": [{"itemSectionRenderer": {"contents": rows}}, more("sugeridas")]}}}


def feed(rows, token=None):
    out = {"contents": rows}
    if token:
        out["more"] = {"continuationCommand": {"token": token}}
    return out


def search(request):
    if request.get("continuation") == "pagina2":
        return feed([video_row("corto______", "repetido"), video_row("largo______", "Página dos", "1:02:03")])
    if request.get("query") == "nada":
        return feed([])
    return feed([video_row("corto______", "Primero: “música” 🎵"), video_row("corto2_____", "Segundo"),
                 {"videoRenderer": {"videoId": "inexistente", "title": {"simpleText": "No disponible"}}}], "pagina2")


STATIONS = [
    {"name": "  Radio   Uno ", "url": "x", "url_resolved": BASE + "/icy/radio.mp3", "countrycode": "AR", "codec": "MP3", "bitrate": 192},
    {"name": "Repetida", "url_resolved": BASE + "/icy/radio.mp3", "countrycode": "AR", "codec": "MP3", "bitrate": 0},
    {"name": "Sin dirección", "url_resolved": "", "url": "", "countrycode": "AR"},
    {"name": "Radio HLS", "url_resolved": BASE + "/vivo/lista.m3u8", "countrycode": "UY", "codec": "AAC", "bitrate": 0},
]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def answer(self, body, kind="application/json", status=200, headers=()):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode()
        elif isinstance(body, str):
            body = body.encode()
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def file(self, name, cut=0, ranges=True, limit=None):
        """El archivo o el rango pedido. cut: cierra despues de esos bytes."""
        data = load(name)
        kind = TYPES.get(os.path.splitext(name)[1], "application/octet-stream")
        first, last, status, headers = 0, len(data) - 1, 200, []
        asked = self.headers.get("Range")
        if asked and ranges:
            a, b = asked.removeprefix("bytes=").split("-")
            first, last = int(a), min(int(b) if b else last, last)
            status, headers = 206, [("Content-Range", f"bytes {first}-{last}/{len(data)}")]
        if limit and (status != 206 or last - first + 1 > limit):
            return self.answer("pedazo demasiado grande", "text/plain", 400)
        part = data[first:last + 1]
        if not cut or cut >= len(part):
            return self.answer(part, kind, status, headers)
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(part)))
        for h in headers:
            self.send_header(*h)
        self.end_headers()
        self.wfile.write(part[:cut])
        self.close()

    def close(self):
        self.wfile.flush()
        self.close_connection = True
        self.connection.shutdown(socket.SHUT_RDWR)

    def radio(self, name, seconds=0):
        """Una radio: empieza en cualquier parte del audio y no termina."""
        data = load(name)
        ogg = name.endswith(("opus", "ogg"))        # un Ogg empieza por sus cabeceras
        want = self.headers.get("Icy-MetaData") == "1" and not ogg
        metaint = 8000
        head = "ICY 200 OK\r\n" if want else "HTTP/1.0 200 OK\r\n"
        head += f"Content-Type: {TYPES[os.path.splitext(name)[1]]}\r\n"
        if want:
            head += f"icy-name: Prueba\r\nicy-metaint: {metaint}\r\n"
        self.wfile.write((head + "\r\n").encode())
        limit = len(data) * seconds // 3 if seconds else 1 << 40
        at, sent, title = 0 if ogg else 1001, 0, 0
        while sent < limit:
            chunk = (data[at:] + data)[:metaint]
            if ogg:
                chunk, at = data, 0
            else:
                at = (at + len(chunk)) % len(data)
            self.wfile.write(chunk)
            sent += len(chunk)
            if want:
                text = b"StreamTitle='Artista - Tema %d';" % (title // 40) if title % 40 == 0 else b""
                title += 1
                blocks = (len(text) + 15) // 16
                self.wfile.write(bytes([blocks]) + text.ljust(blocks * 16, b"\0"))
        self.close()

    def live(self):
        """Una lista en vivo: los segmentos de hls/video.m3u8, de a uno por segundo."""
        last = 5 + int(time.time() - START)
        lines = ["#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:2", f"#EXT-X-MEDIA-SEQUENCE:{last - 4}"]
        for n in range(last - 4, last + 1):
            lines += ["#EXTINF:2.0,", f"../a/hls/video{n % 9:03d}.ts"]
        self.answer("\n".join(lines) + "\n", TYPES[".m3u8"])

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        client = request["context"]["client"]["clientName"]
        path = urlparse(self.path).path
        if path.startswith("/youtubei/") and "prettyPrint=false" not in self.path:
            self.answer({"error": {"code": 400, "message": "falta prettyPrint=false"}}, status=400)
        elif path == "/youtubei/v1/player":
            self.answer(player(request["videoId"], client, request["context"]["client"].get("visitorData", ""),
                               self.client_address[0] == "::1"))
        elif path == "/youtubei/v1/visitor_id":
            self.answer({"responseContext": {"visitorData": f"sesion{count('visitante')}"}})
        elif path == "/youtubei/v1/search":
            self.answer(search(request))
        elif path == "/youtubei/v1/browse":
            if request.get("browseId") == "VLPLprueba12345":
                self.answer(feed([video_row("corto______", "Uno"), video_row("corto2_____", "Dos")]))
            elif request.get("browseId") == "VLPLL3kXj-prueba":
                self.answer(playlist_page(0, 100, "sigue"))
            elif request.get("continuation") == "sigue":
                self.answer(playlist_page(100, 123))
            elif request.get("continuation") == "sugeridas":
                self.answer(feed([video_row("sugerido___", "No es de la lista")]))
            else:
                self.answer({"error": {"code": 404, "message": "no existe"}}, status=404)
        else:
            self.answer({}, status=404)

    def do_GET(self):
        url = urlparse(self.path)
        parts = url.path.strip("/").split("/", 1)
        kind, rest = parts[0], parts[1] if len(parts) > 1 else ""
        query = {k: v[0] for k, v in parse_qs(url.query).items()}
        if kind == "a":
            self.file(rest)
        elif kind == "videoplayback":
            if count(self.path) > int(query["limite"]):
                self.answer("", "text/plain", 403)
            else:
                self.file(rest, limit=MIB)
        elif kind == "corta":                       # cada pedido trae 150 KB y se corta
            self.file(rest, cut=150000)
        elif kind == "muere":                       # trae una parte, y despues no contesta mas
            if count(self.path) == 1 or not self.headers.get("Range"):
                self.file(rest, cut=300000)
            else:
                self.answer("", "text/plain", 503)
        elif kind == "sinrango":
            self.file(rest, ranges=False)
        elif kind == "icy":
            self.radio(rest)
        elif kind == "icycorta":
            self.radio(rest, 6)
        elif kind == "salta":
            self.answer("", "text/plain", 302, [("Location", "/icy/radio.mp3")])
        elif kind == "lista.m3u":
            self.answer("#EXTM3U\n#EXTINF:-1,Radio\n/lista.pls\n", "audio/x-mpegurl")
        elif kind == "lista.pls":
            self.answer(f"[playlist]\nNumberOfEntries=1\nFile1={BASE}/icy/radio.mp3\n", "audio/x-scpls")
        elif kind == "circular.m3u":
            self.answer("/circular.m3u\n", "audio/x-mpegurl")
        elif kind == "pagina":
            self.answer("<html>hola</html>", "text/html; charset=utf-8")
        elif kind == "vivo" and rest == "maestra.m3u8":
            self.answer("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=9000000\n/no.m3u8\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=800000,CODECS=\"avc1.4d,mp4a.40.2\"\nlista.m3u8\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=100000\n/no.m3u8\n", TYPES[".m3u8"])
        elif kind == "vivo":
            self.live()
        elif kind == "cuelga":
            time.sleep(40)
        elif kind == "json":                        # el catalogo de radios
            self.answer(STATIONS if query.get("countrycode") != "ZZ" else [])
        else:
            self.answer("no", "text/plain", 503 if kind == "caido" else 404)


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, address):
        if not isinstance(sys.exc_info()[1], OSError):     # que el cliente corte es normal
            super().handle_error(request, address)


class Server6(Server):
    address_family = socket.AF_INET6


for other in (Server6(("::1", PORT), Handler), Server(("127.0.0.1", PORT + 100), Handler)):
    threading.Thread(target=other.serve_forever, daemon=True).start()
Server(("127.0.0.1", PORT), Handler).serve_forever()
