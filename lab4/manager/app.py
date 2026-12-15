import json
import os
import signal
import socket
import sys
import threading
import uuid
from datetime import datetime, timezone
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

import redis


BROKER_HOST = os.getenv("BROKER_HOST", "broker")
BROKER_PORT = int(os.getenv("BROKER_PORT", "6379"))
MANAGER_PORT = int(os.getenv("MANAGER_PORT", "8080"))
MAX_RECENT_NOTIFICATIONS = int(os.getenv("MAX_RECENT_NOTIFICATIONS", "200"))

MANAGER_ID = socket.gethostname()

redis_pool = redis.ConnectionPool(
    host=BROKER_HOST,
    port=BROKER_PORT,
    decode_responses=True,
    socket_connect_timeout=5,
    socket_timeout=10,
)


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).isoformat()


def log(message: str) -> None:
    print(f"[{utc_now_iso()}] [manager:{MANAGER_ID}] {message}", flush=True)


def get_redis() -> redis.Redis:
    return redis.Redis(connection_pool=redis_pool)


def validate_notification(recipient, message) -> tuple[str, str]:
    if not isinstance(recipient, str):
        raise ValueError("Поле 'recipient' должно быть строкой")
    if not isinstance(message, str):
        raise ValueError("Поле 'message' должно быть строкой")
    recipient_str = recipient.strip()
    message_str = message.strip()
    if not recipient_str:
        raise ValueError("Поле 'recipient' не должно быть пустым")
    if not message_str:
        raise ValueError("Поле 'message' не должно быть пустым")
    if len(recipient_str) > 120:
        raise ValueError("Поле 'recipient' слишком длинное (максимум 120 символов)")
    if len(message_str) > 1000:
        raise ValueError("Поле 'message' слишком длинное (максимум 1000 символов)")
    return recipient_str, message_str


def parse_batch_params(body: dict) -> tuple[int, str, str]:
    raw_count = body.get("count", 15)
    if isinstance(raw_count, (bool, float)) or not isinstance(raw_count, (int, str)):
        raise ValueError("Параметр 'count' должен быть целым числом от 1 до 200")
    try:
        count = int(raw_count)
    except (TypeError, ValueError) as exc:
        raise ValueError("Параметр 'count' должен быть целым числом от 1 до 200") from exc
    if count < 1 or count > 200:
        raise ValueError("Параметр 'count' должен быть от 1 до 200")

    raw_prefix = body.get("recipient_prefix", "user")
    if not isinstance(raw_prefix, str):
        raise ValueError("Поле 'recipient_prefix' должно быть строкой")
    prefix = raw_prefix.strip() or "user"

    raw_msg = body.get("message", "Тестовое уведомление")
    if not isinstance(raw_msg, str):
        raise ValueError("Поле 'message' должно быть строкой")
    base_msg = raw_msg.strip()
    if not base_msg:
        raise ValueError("Поле 'message' не должно быть пустым")

    return count, prefix, base_msg


def serialize_notification(notif_id: str, raw: dict) -> dict:
    if not raw:
        return {}

    duration_ms = None
    if raw.get("duration_ms"):
        try:
            duration_ms = float(raw["duration_ms"])
        except ValueError:
            duration_ms = None

    return {
        "id": notif_id,
        "recipient": raw.get("recipient", ""),
        "message": raw.get("message", ""),
        "status": raw.get("status", "unknown"),
        "worker_id": raw.get("worker_id") or None,
        "created_at": raw.get("created_at") or None,
        "started_at": raw.get("started_at") or None,
        "sent_at": raw.get("sent_at") or None,
        "duration_ms": duration_ms,
        "error": raw.get("error") or None,
    }


def enqueue_notifications(client: redis.Redis, items: list[tuple[str, str]]) -> list[dict]:
    now = utc_now_iso()
    created = []
    pipe = client.pipeline()

    for recipient, message in items:
        notif_id = uuid.uuid4().hex[:12]
        notif_key = f"notification:{notif_id}"
        mapping = {
            "recipient": recipient,
            "message": message,
            "status": "queued",
            "created_at": now,
            "worker_id": "",
            "started_at": "",
            "sent_at": "",
            "duration_ms": "",
            "error": "",
        }
        pipe.hset(notif_key, mapping=mapping)
        pipe.expire(notif_key, 3600)
        pipe.lpush("notifications:recent", notif_id)
        pipe.rpush("queue:notifications", notif_id)
        created.append(
            {
                "id": notif_id,
                "recipient": recipient,
                "message": message,
                "status": "queued",
                "created_at": now,
            }
        )

    pipe.ltrim("notifications:recent", 0, MAX_RECENT_NOTIFICATIONS - 1)
    pipe.incrby("stats:total_queued", len(items))
    pipe.execute()
    return created


def collect_stats(client: redis.Redis) -> dict:
    queue_length = client.llen("queue:notifications")
    total_queued = int(client.get("stats:total_queued") or 0)
    total_sent = int(client.get("stats:total_sent") or 0)
    total_failed = int(client.get("stats:total_failed") or 0)
    total_duration_ms = float(client.get("stats:total_duration_ms") or 0.0)
    avg_duration_ms = (
        round(total_duration_ms / total_sent, 2) if total_sent > 0 else 0.0
    )

    raw_worker_counts = client.hgetall("stats:workers")
    active_workers = []
    active_ids = set()

    for key in client.scan_iter("worker:heartbeat:*"):
        raw_hb = client.get(key)
        if not raw_hb:
            continue
        try:
            hb = json.loads(raw_hb)
            wid = hb.get("worker_id", "")
            if wid:
                hb["sent_count"] = int(raw_worker_counts.get(wid, 0))
                active_ids.add(wid)
                active_workers.append(hb)
        except json.JSONDecodeError:
            continue

    active_workers.sort(key=lambda item: item.get("worker_id", ""))

    all_worker_ids = sorted(set(raw_worker_counts.keys()) | active_ids)
    distribution = []
    for wid in all_worker_ids:
        count = int(raw_worker_counts.get(wid, 0))
        share = round((count / total_sent) * 100, 1) if total_sent > 0 else 0.0
        distribution.append(
            {
                "worker_id": wid,
                "sent_notifications": count,
                "share_percent": share,
                "active": wid in active_ids,
            }
        )

    return {
        "manager_id": MANAGER_ID,
        "queue_length": queue_length,
        "total_queued": total_queued,
        "total_sent": total_sent,
        "total_failed": total_failed,
        "avg_duration_ms": avg_duration_ms,
        "active_workers_count": len(active_workers),
        "active_workers": active_workers,
        "worker_distribution": distribution,
    }


class ManagerHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args) -> None:
        pass

    def send_json(self, status: int, payload: dict) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def read_json_body(self) -> dict:
        length = int(self.headers.get("Content-Length", "0") or 0)
        if length <= 0:
            return {}
        if length > 1_048_576:
            raise ValueError("Слишком большой размер тела запроса")
        raw = self.rfile.read(length)
        try:
            data = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ValueError(f"Некорректный JSON: {exc}") from exc
        if not isinstance(data, dict):
            raise ValueError("Тело запроса должно быть JSON-объектом")
        return data

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path
        query = parse_qs(parsed.query)

        try:
            if path == "/":
                self.send_json(
                    HTTPStatus.OK,
                    {
                        "service": "notification-dispatcher",
                        "manager_id": MANAGER_ID,
                        "endpoints": [
                            "GET /api/health",
                            "POST /api/notifications",
                            "POST /api/notifications/batch",
                            "GET /api/notifications",
                            "GET /api/notifications/<id>",
                            "GET /api/stats",
                            "POST /api/stats/reset",
                        ],
                    },
                )
                return

            client = get_redis()

            if path == "/api/health":
                client.ping()
                self.send_json(
                    HTTPStatus.OK,
                    {
                        "status": "ok",
                        "manager_id": MANAGER_ID,
                        "broker": "connected",
                    },
                )
                return

            if path == "/api/stats":
                self.send_json(HTTPStatus.OK, collect_stats(client))
                return

            if path == "/api/notifications":
                limit = int(query.get("limit", ["30"])[0])
                limit = max(1, min(limit, MAX_RECENT_NOTIFICATIONS))
                ids = client.lrange("notifications:recent", 0, limit - 1)
                pipe = client.pipeline()
                for nid in ids:
                    pipe.hgetall(f"notification:{nid}")
                rows = pipe.execute()
                items = [
                    serialize_notification(nid, row)
                    for nid, row in zip(ids, rows)
                    if row
                ]
                self.send_json(HTTPStatus.OK, {"notifications": items, "count": len(items)})
                return

            if path.startswith("/api/notifications/"):
                notif_id = path[len("/api/notifications/"):].strip("/")
                if not notif_id or "/" in notif_id:
                    self.send_json(HTTPStatus.NOT_FOUND, {"error": "Маршрут не найден"})
                    return
                row = client.hgetall(f"notification:{notif_id}")
                if not row:
                    self.send_json(
                        HTTPStatus.NOT_FOUND,
                        {"error": f"Уведомление '{notif_id}' не найдено"},
                    )
                    return
                self.send_json(HTTPStatus.OK, serialize_notification(notif_id, row))
                return

            self.send_json(HTTPStatus.NOT_FOUND, {"error": "Маршрут не найден"})
        except redis.RedisError as exc:
            self.send_json(
                HTTPStatus.SERVICE_UNAVAILABLE,
                {"status": "degraded", "error": f"Ошибка связи с брокером: {exc}"},
            )
        except ValueError as exc:
            self.send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})

    def do_POST(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path

        try:
            client = get_redis()

            if path == "/api/notifications":
                body = self.read_json_body()
                recipient, message = validate_notification(
                    body.get("recipient", "user@example.com"),
                    body.get("message", "Тестовое уведомление"),
                )
                created = enqueue_notifications(client, [(recipient, message)])
                log(f"Уведомление {created[0]['id']} для '{recipient}' поставлено в очередь")
                self.send_json(HTTPStatus.ACCEPTED, created[0])
                return

            if path == "/api/notifications/batch":
                body = self.read_json_body()
                count, prefix, base_msg = parse_batch_params(body)

                batch_tag = uuid.uuid4().hex[:6]
                items = [
                    validate_notification(
                        f"{prefix}_{idx}@example.com",
                        f"{base_msg} (#{idx}, серия {batch_tag})",
                    )
                    for idx in range(1, count + 1)
                ]
                created = enqueue_notifications(client, items)
                log(f"Поставлен пакет из {count} уведомлений (серия {batch_tag})")
                self.send_json(
                    HTTPStatus.ACCEPTED,
                    {
                        "batch_id": batch_tag,
                        "count": len(created),
                        "notification_ids": [item["id"] for item in created],
                    },
                )
                return

            if path == "/api/stats/reset":
                pipe = client.pipeline()
                pipe.delete(
                    "queue:notifications",
                    "notifications:recent",
                    "stats:workers",
                    "stats:total_queued",
                    "stats:total_sent",
                    "stats:total_failed",
                    "stats:total_duration_ms",
                )
                pipe.execute()
                log("Очередь уведомлений и статистика сброшены")
                self.send_json(HTTPStatus.OK, {"status": "reset"})
                return

            self.send_json(HTTPStatus.NOT_FOUND, {"error": "Маршрут не найден"})
        except redis.RedisError as exc:
            self.send_json(
                HTTPStatus.SERVICE_UNAVAILABLE,
                {"error": f"Ошибка связи с брокером: {exc}"},
            )
        except ValueError as exc:
            self.send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})


def main() -> int:
    server = ThreadingHTTPServer(("0.0.0.0", MANAGER_PORT), ManagerHandler)

    def handle_signal(signum, _frame) -> None:
        log(f"Получен сигнал {signum}, остановка HTTP-сервера...")
        threading.Thread(target=server.shutdown, daemon=True).start()

    signal.signal(signal.SIGTERM, handle_signal)
    signal.signal(signal.SIGINT, handle_signal)

    log(f"Сервис рассылки (manager) запущен на порту {MANAGER_PORT}, брокер {BROKER_HOST}:{BROKER_PORT}")
    try:
        server.serve_forever()
    finally:
        server.server_close()
        redis_pool.disconnect()
        log("Управляющий сервис остановлен.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
